/********************************************* HLE BIOS Tests *********************************************
 * @file test_bios.c
 * @author Lubrin, Clarence, U.
 * @details High-level-emulated BIOS tests: ROM layout and trap stubs, POST (vector table, BIOS data area, PIC / PIT
 *          defaults, bootstrap), the trap / IRET mechanism, and the services INT 10h video, INT 11h equipment,
 *          INT 12h memory size, INT 13h diskette, INT 15h system, INT 16h keyboard, INT 19h bootstrap, INT 1Ah time,
 *          plus the IRQ0 / IRQ1 / IRQ6 handlers (register contracts per Ralf Brown's Interrupt List).
 *
 * The BIOS is driven the way a guest drives it: registers are loaded, a real-mode interrupt is delivered through
 * the vector table POST wrote, and the stub it lands on is handed to bios_trap(). The machine side is real memory,
 * a real CPU and a real FDC with a temporary disk image. Every I/O port below 400h is a fake board that records
 * the writes and plays back keyboard scan codes, CRTC registers and CMOS clock registers.
 */
#include <stdlib.h>
#include "temp_file.h"
#include "test.h"
#include "machine/machine.h"

#define RAM_BYTES   (32u << 20)                 // 32 MiB: 15 MiB below 16 MiB + 16 MiB above it
#define EXT_KB      ((RAM_BYTES >> 10) - 1024)  // 31744 KiB above 1 MiB
#define SIZE_144M   1474560u
#define SIZE_720K   737280u
#define TEXT_BASE   0xB8000u
#define BLANK       0x0720                      // space, grey on black

#define CALLER_CS   0x2000                      // where the "guest program" is when it issues INT n
#define CALLER_IP   0x0100
#define CALLER_SS   0x3000
#define CALLER_SP   0x1000

#define PORT_COUNT  0x400
#define LOG_MAX     2048

static Machine m;
static Machine saved;           // the machine as it was just before bios_init
static BIOS    kept;
static bool    init_wiped;      // bios_init disturbed something outside the BIOS
static int     init_result;
static u8      text_ram[0x8000];            // B8000h-BFFFFh, plain RAM in place of the VGA
static char    image_path[TEMP_PATH_MAX];
static char    hd_path[TEMP_PATH_MAX];
static u32     stub;                        // linear address the last INT landed on

/* fake board: every write is logged, a few ports answer reads */
static struct {
    u16 port;
    u8  value;
} port_log[LOG_MAX];
static int port_log_n;
static u8  crtc[256], crtc_index;
static u8  rtc[128],  rtc_index;
static u8  scan_queue[16];
static int scan_n, scan_pos;
static u8  pic_isr, pic_mask;               // what the fake master PIC answers on ports 20h and 21h
static u8  kbc_status;                      // what the fake keyboard controller answers on port 64h
static u8  ac[32], ac_index;                // the fake attribute controller behind ports 3C0h and 3C1h
static bool ac_data;                        // the next write to 3C0h is data, not an index
static u8  dac[256][3];                     // the fake colour registers behind ports 3C7h, 3C8h and 3C9h
static u8  dac_index, dac_part;             // the register in turn, and which of its three levels

static u32 fake_io_read(void *ctx, u16 port, u8 size) {
    (void) ctx;
    (void) size;
    switch(port) {
        case 0x20:  return pic_isr;
        case 0x21:  return pic_mask;
        case 0x60:  return scan_pos < scan_n ? scan_queue[scan_pos++] : 0x00;
        case 0x64:  return kbc_status;
        case 0x71:  return rtc[rtc_index & 0x7F];
        case 0x3C1: return ac[ac_index];
        case 0x3C9: {
            u8 level = dac[dac_index][dac_part];
            if(++dac_part == 3) { dac_part = 0; dac_index++; }
            return level;
        }
        case 0x3D5: return crtc[crtc_index];
        case 0x3DA: ac_data = false; return 0x00;   // reading the status resets the flip flop
        default:    return 0xFF;
    }
}
static void fake_io_write(void *ctx, u16 port, u8 size, u32 value) {
    (void) ctx;
    (void) size;
    if(port_log_n < LOG_MAX) {
        port_log[port_log_n].port  = port;
        port_log[port_log_n].value = (u8) value;
        port_log_n++;
    }
    switch(port) {
        case 0x70:  rtc_index  = (u8) value;        break;
        case 0x3C0:
            if(ac_data) ac[ac_index] = (u8) value;
            else        ac_index = (u8) value & 0x1F;
            ac_data = !ac_data;
            break;
        case 0x3C7:
        case 0x3C8: dac_index = (u8) value; dac_part = 0;   break;
        case 0x3C9:
            dac[dac_index][dac_part] = (u8) value;
            if(++dac_part == 3) { dac_part = 0; dac_index++; }
            break;
        case 0x3D4: crtc_index = (u8) value;        break;
        case 0x3D5: crtc[crtc_index] = (u8) value;  break;
        default:    break;
    }
}
static void fake_set_irq(void *ctx, u8 irq, bool level) {
    (void) ctx;
    (void) irq;
    (void) level;
}
static const IRQLine line6 = { fake_set_irq, NULL, 6 };

/* how many times port was written */
static int writes_to(u16 port) {
    int n = 0;
    for(int i = 0; i < port_log_n; i++)
        if(port_log[i].port == port) n++;
    return n;
}
/* the n-th value written to port (0-based), -1 if there were fewer */
static int nth_write(u16 port, int n) {
    for(int i = 0; i < port_log_n; i++)
        if(port_log[i].port == port && n-- == 0) return port_log[i].value;
    return -1;
}
/* end-of-interrupt commands sent to the master PIC */
static int eoi_count(void) {
    int n = 0;
    for(int i = 0; i < port_log_n; i++)
        if(port_log[i].port == 0x20 && port_log[i].value == 0x20) n++;
    return n;
}
static void scan(u8 code) {
    scan_queue[scan_n++] = code;
}

static void set8(u8 reg, u8 v) {
    cpu_set_reg(&m.cpu, reg, SIZE_BYTE, v);
}
static void set16(u8 reg, u16 v) {
    cpu_set_reg(&m.cpu, reg, SIZE_WORD, v);
}
static void set32(u8 reg, u32 v) {
    cpu_set_reg(&m.cpu, reg, SIZE_DWORD, v);
}
static u8 get8(u8 reg) {
    return (u8) cpu_get_reg(&m.cpu, reg, SIZE_BYTE);
}
static u16 get16(u8 reg) {
    return (u16) cpu_get_reg(&m.cpu, reg, SIZE_WORD);
}
static u32 get32(u8 reg) {
    return cpu_get_reg(&m.cpu, reg, SIZE_DWORD);
}
static void set_flag(u32 mask, bool on) {
    cpu_set_eflags(&m.cpu, on ? mask : 0, mask);
}
static bool flag(u32 mask) {
    return (cpu_get_eflags(&m.cpu) & mask) != 0;
}
static u32 pc(void) {
    return m.cpu.seg[SEG_CS].base + m.cpu.eip;
}
static bool at_caller(void) {
    return m.cpu.seg[SEG_CS].selector == CALLER_CS && m.cpu.eip == CALLER_IP
        && get16(REG_ESP) == CALLER_SP;
}
/* what INT n does in real mode, then the fetch hook: push the frame, jump through the vector, trap the stub */
static bool call(u8 vector) {
    cpu_deliver_real_mode(&m.cpu, vector);
    stub = pc();
    if(!bios_is_entry_point(&m.bios, stub)) return false;
    bios_trap(&m.bios, stub);
    return true;
}
static u16 cell(u8 row, u8 col) {
    return mem_read16(&m.mem, TEXT_BASE + ((u32) row * 80 + col) * 2);
}
static void poke_cell(u8 row, u8 col, u16 value) {
    mem_write16(&m.mem, TEXT_BASE + ((u32) row * 80 + col) * 2, value);
}
static void place_cursor(u8 row, u8 col) {
    bios_bda_write16(&m.bios, BDA_CURSOR_POS, ((u16) row << 8) | col);
}
static u16 cursor(void) {
    return bios_bda_read16(&m.bios, BDA_CURSOR_POS);    // row high byte, column low byte
}
static u16 crtc_cursor(void) {
    return ((u16) crtc[0x0E] << 8) | crtc[0x0F];
}
/* true if the characters of s are on screen starting at row, col */
static bool screen_shows(u8 row, u8 col, const char *s) {
    for(size_t i = 0; s[i]; i++)
        if((cell(row, (u8) (col + i)) & 0xFF) != (u8) s[i]) return false;
    return true;
}
static void blank_screen(void) {
    for(u32 c = 0; c < 80 * 25; c++)
        mem_write16(&m.mem, TEXT_BASE + c * 2, BLANK);
    place_cursor(0, 0);
}
static u32 ticks(void) {
    return bios_bda_read16(&m.bios, BDA_TIMER_TICKS) | ((u32) bios_bda_read16(&m.bios, BDA_TIMER_TICKS + 2) << 16);
}

/* every byte of sector lba is a function of the lba and its offset, so any mix-up shows */
static u8 pattern(u32 lba, u32 i) {
    return (u8) (lba * 7 + i);
}
/* a patterned image in drive A; a bootable one ends sector 0 with 55h AAh */
static void insert_disk(u32 size, bool bootable) {
    temp_path(image_path, "bios");
    FILE *f = fopen(image_path, "wb");
    u8 sector[512];
    for(u32 lba = 0; lba < size / 512; lba++) {
        for(u32 i = 0; i < 512; i++)
            sector[i] = pattern(lba, i);
        if(lba == 0) {
            sector[510] = bootable ? 0x55 : 0x00;
            sector[511] = bootable ? 0xAA : 0x00;
        }
        fwrite(sector, 1, 512, f);
    }
    fclose(f);
    fdc_attach_image(&m.fdc, 0, image_path, false);
}
static void eject_disk(void) {
    fdc_detach_image(&m.fdc, 0);
    if(image_path[0]) remove(image_path);
    image_path[0] = '\0';
}
/* true if the 512 bytes of guest memory at addr are sector lba of the image */
static bool memory_holds_sector(u32 addr, u32 lba) {
    for(u32 i = 0; i < 512; i++)
        if(mem_read8(&m.mem, addr + i) != pattern(lba, i)) return false;
    return true;
}
/* INT 13h AH=02h: read count sectors at C/H/S of drive A to ES:BX */
static void read_sectors(u16 cyl, u8 head, u8 sector, u8 count, u16 es, u16 bx) {
    segment_load_real_mode(&m.cpu, SEG_ES, es);
    set16(REG_EBX, bx);
    set8(REG_AH, 0x02);
    set8(REG_AL, count);
    set8(REG_CH, cyl & 0xFF);
    set8(REG_CL, (u8) (sector | ((cyl >> 8) << 6)));
    set8(REG_DH, head);
    set8(REG_DL, 0x00);
    call(BIOS_INT_DISK);
}

/* a machine as machine_create leaves it: memory, CPU, FDC, BIOS initialised and its ROM mapped. No POST yet. */
static void fresh(void) {
    static const CPUHooks no_hooks;
    if(m.mem.ram) mem_destroy(&m.mem);
    hd_detach(&m.hd);                               // a case that failed may have left its image open
    memset(&m, 0, sizeof m);
    memset(text_ram, 0, sizeof text_ram);
    memset(crtc, 0, sizeof crtc);
    memset(rtc, 0, sizeof rtc);
    port_log_n = scan_n = scan_pos = 0;
    crtc_index = rtc_index = 0;
    pic_isr  = 0x00;                                // nothing in service
    pic_mask = 0xB8;                                // as POST leaves it
    kbc_status = 0xFF;                              // floating bus, so a mouse byte is always waiting
    memset(ac, 0, sizeof ac);
    ac[0x10] = 0x0C;                                // mode 03h, line graphics and blink
    ac_index = 0;
    ac_data  = false;
    memset(dac, 0, sizeof dac);
    dac_index = dac_part = 0;
    image_path[0] = '\0';
    stub = 0;

    mem_init(&m.mem, RAM_BYTES);
    mem_map_ram(&m.mem, TEXT_BASE, text_ram, sizeof text_ram, "text");
    iobus_init(&m.io);
    iobus_register(&m.io, 0x000, PORT_COUNT, fake_io_read, fake_io_write, NULL, "fake board");
    cpu_init(&m.cpu, &cpu_model_i386dx, &m.mem, &m.io, &no_hooks);
    fdc_init(&m.fdc, &line6, &m.dma);
    m.fdc.clock = &m.clock;
    cmos_set_floppy_types(&m.cmos, 4, 0);           // drive A is 1.44 MB, no drive B

    // bios_init may only touch the BIOS. If it disturbs the rest of the machine, note it for
    // init_leaves_the_rest_of_the_machine_alone and put the machine back so the other cases can still run.
    saved = m;
    init_result = bios_init(&m.bios, &m);
    init_wiped = m.mem.ram != saved.mem.ram || m.cpu.mem != saved.cpu.mem;
    if(init_wiped) {
        kept = m.bios;
        m = saved;
        m.bios = kept;
    }
    bios_build_rom(&m.bios);
    mem_map_rom(&m.mem, BIOS_ROM_BASE, m.bios.rom, BIOS_ROM_SIZE, "bios");
}
/* after POST with an empty drive, parked in a "guest program" that is about to issue INT n */
static void fresh_ready(void) {
    fresh();
    bios_post(&m.bios);                             // no disk: prints its message and halts
    m.cpu.halted = false;
    segment_load_real_mode(&m.cpu, SEG_CS, CALLER_CS);
    segment_load_real_mode(&m.cpu, SEG_SS, CALLER_SS);
    segment_load_real_mode(&m.cpu, SEG_DS, 0x0000);
    segment_load_real_mode(&m.cpu, SEG_ES, 0x0000);
    m.cpu.eip = CALLER_IP;
    set32(REG_ESP, CALLER_SP);
    set32(REG_EAX, 0);
    set32(REG_EBX, 0);
    set32(REG_ECX, 0);
    set32(REG_EDX, 0);
    set_flag(EFLAGS_CF | EFLAGS_ZF, false);
    set_flag(EFLAGS_IF, true);
    blank_screen();
    m.bios.trap_count = m.bios.services_handled = m.bios.services_unhandled = 0;
    port_log_n = 0;
}

/* ---------------------------------------------------------------- init and ROM */

TEST_CASE(init_leaves_the_rest_of_the_machine_alone) {
    fresh();
    TEST_ASSERT_EQ_U32(init_result, 0);
    TEST_ASSERT(!init_wiped);                       // memory and CPU are as they were before bios_init
    TEST_ASSERT(m.bios.m == &m);
}
TEST_CASE(init_sizes_memory_from_the_machine) {
    fresh();
    TEST_ASSERT_EQ_U32(m.bios.ext_mem_kb, EXT_KB);
    // conventional memory ends where the EBDA begins
    TEST_ASSERT_EQ_U32(m.bios.base_mem_kb * 1024, (u32) BIOS_EBDA_SEGMENT << 4);
    TEST_ASSERT_EQ_U32(m.bios.boot_order[0], 0x00);
    TEST_ASSERT(!m.bios.int13_extensions);
}
TEST_CASE(init_builds_the_e820_map) {
    fresh();
    TEST_ASSERT(m.bios.e820_count >= 2);
    TEST_ASSERT(m.bios.e820_count <= BIOS_E820_MAX);
    const E820Entry *first = &m.bios.e820[0];
    const E820Entry *last  = &m.bios.e820[m.bios.e820_count - 1];
    TEST_ASSERT(first->base == 0);
    TEST_ASSERT(first->length == (u64) m.bios.base_mem_kb * 1024);
    TEST_ASSERT_EQ_U32(first->type, E820_USABLE);
    TEST_ASSERT(last->base == 0x100000);
    TEST_ASSERT(last->length == RAM_BYTES - 0x100000);
    TEST_ASSERT_EQ_U32(last->type, E820_USABLE);
    // ascending, no overlap, and the BIOS ROM is never handed out as usable
    for(u8 i = 0; i < m.bios.e820_count; i++) {
        const E820Entry *e = &m.bios.e820[i];
        if(i > 0) TEST_ASSERT(e->base >= e[-1].base + e[-1].length);
        if(e->type == E820_USABLE)
            TEST_ASSERT(e->base + e->length <= BIOS_ROM_BASE || e->base >= BIOS_ROM_BASE + BIOS_ROM_SIZE);
    }
}
TEST_CASE(rom_has_reset_jump_and_id_bytes) {
    fresh();
    // read through guest memory, so the mapping is checked too
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0xFFFF0), 0xEA);               // JMP FAR
    u16 target = mem_read16(&m.mem, 0xFFFF1);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, 0xFFFF3), BIOS_ROM_SEGMENT);
    TEST_ASSERT(!bios_is_entry_point(&m.bios, BIOS_ROM_BASE + target)); // lands on code, not on a trap stub
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0xFFFFE), 0xFC);               // model byte: PC/AT
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0xFFFF7), '/');                // date MM/DD/YY
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0xFFFFA), '/');
    // unused ROM reads as FFh from the first byte to the last gap
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, BIOS_ROM_BASE), 0xFF);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, BIOS_ROM_BASE + 0x8000), 0xFF);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0xFFFFD), 0xFF);
}
TEST_CASE(rom_stubs_are_entry_points) {
    static const u8 serviced[] = {
        BIOS_INT_TIMER_IRQ0, BIOS_INT_KBD_IRQ1, BIOS_INT_FLOPPY_IRQ6, BIOS_INT_VIDEO, BIOS_INT_EQUIPMENT,
        BIOS_INT_MEMSIZE, BIOS_INT_DISK, BIOS_INT_SYSTEM, BIOS_INT_KEYBOARD, BIOS_INT_BOOTSTRAP, BIOS_INT_TIME
    };
    fresh();
    for(size_t i = 0; i < sizeof serviced; i++) {
        u32 entry = m.bios.entry_points[serviced[i]];
        TEST_ASSERT(entry >= BIOS_ROM_BASE && entry < BIOS_ROM_BASE + BIOS_ROM_SIZE);
        TEST_ASSERT(bios_is_entry_point(&m.bios, entry));
        TEST_ASSERT_EQ_U32(mem_read8(&m.mem, entry), 0xCF);             // IRET
        for(size_t j = 0; j < i; j++)
            TEST_ASSERT(entry != m.bios.entry_points[serviced[j]]);     // one stub per service
    }
    // the catch-all stub traps too
    u32 catch_all = m.bios.entry_points[BIOS_INT_UNHANDLED];
    TEST_ASSERT(catch_all != 0);
    TEST_ASSERT(bios_is_entry_point(&m.bios, catch_all));
    // ordinary addresses do not
    TEST_ASSERT(!bios_is_entry_point(&m.bios, 0x00000));
    TEST_ASSERT(!bios_is_entry_point(&m.bios, 0x07C00));
    TEST_ASSERT(!bios_is_entry_point(&m.bios, BIOS_ROM_BASE));
    TEST_ASSERT(!bios_is_entry_point(&m.bios, 0xFFFF0));
    TEST_ASSERT(!bios_is_entry_point(&m.bios, BIOS_ROM_BASE + BIOS_DISKETTE_TABLE));
}

/* ---------------------------------------------------------------- POST */

TEST_CASE(post_builds_the_vector_table) {
    fresh();
    bios_post(&m.bios);
    // a serviced vector points at its own stub, segment F000h
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, BIOS_INT_DISK * 4 + 2), BIOS_ROM_SEGMENT);
    TEST_ASSERT_EQ_U32(BIOS_ROM_BASE + mem_read16(&m.mem, BIOS_INT_DISK * 4), m.bios.entry_points[BIOS_INT_DISK]);
    TEST_ASSERT_EQ_U32(BIOS_ROM_BASE + mem_read16(&m.mem, BIOS_INT_TIMER_IRQ0 * 4),
                       m.bios.entry_points[BIOS_INT_TIMER_IRQ0]);
    // every other vector points at the catch-all, first and last included
    u32 catch_all = m.bios.entry_points[BIOS_INT_UNHANDLED];
    TEST_ASSERT_EQ_U32(BIOS_ROM_BASE + mem_read16(&m.mem, 0x01 * 4), catch_all);
    TEST_ASSERT_EQ_U32(BIOS_ROM_BASE + mem_read16(&m.mem, 0x21 * 4), catch_all);
    TEST_ASSERT_EQ_U32(BIOS_ROM_BASE + mem_read16(&m.mem, 0xFF * 4), catch_all);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, 0xFF * 4 + 2), BIOS_ROM_SEGMENT);
    // vector 1Eh is data: the 11-byte diskette parameter table, 512-byte sectors, 18 per track
    u32 table = ((u32) mem_read16(&m.mem, BIOS_INT_DISKETTE_PARMS * 4 + 2) << 4)
              + mem_read16(&m.mem, BIOS_INT_DISKETTE_PARMS * 4);
    TEST_ASSERT(!bios_is_entry_point(&m.bios, table));
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, table + 3), 0x02);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, table + 4), 18);
}
/* a zero filled image of sectors sectors attached as the hard disk, call it between fresh and bios_post */
static void insert_hard_disk(u32 sectors) {
    temp_sized(hd_path, "bios_hd", (u64) sectors * 512);
    hd_attach(&m.hd, hd_path);
}
static void eject_hard_disk(void) {
    hd_detach(&m.hd);
    if(hd_path[0]) remove(hd_path);
    hd_path[0] = '\0';
}
/* byte i of the table vector 41h points at, read the way a guest would */
static u8 hd_table(u8 i) {
    u32 base = ((u32) mem_read16(&m.mem, 0x41 * 4 + 2) << 4) + mem_read16(&m.mem, 0x41 * 4);
    return mem_read8(&m.mem, base + i);
}
TEST_CASE(post_without_a_hard_disk_reports_none) {
    fresh();
    bios_post(&m.bios);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_HD_COUNT), 0);
    TEST_ASSERT_EQ_U32(BIOS_ROM_BASE + mem_read16(&m.mem, 0x41 * 4), m.bios.entry_points[BIOS_INT_UNHANDLED]);
}
TEST_CASE(post_counts_the_hard_disk) {
    fresh();
    insert_hard_disk(65536);                        // 32 MiB
    bios_post(&m.bios);

    // Expected: one fixed disk, the equipment word has no bit for it
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_HD_COUNT), 1);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_EQUIPMENT), 0x0025);
    eject_hard_disk();
}
TEST_CASE(post_points_vector_41_at_the_disk_table) {
    fresh();
    insert_hard_disk(65536);
    bios_post(&m.bios);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, 0x41 * 4), BIOS_FIXED_DISK_TABLE);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, 0x41 * 4 + 2), BIOS_ROM_SEGMENT);
    eject_hard_disk();
}
TEST_CASE(post_fills_the_table_with_the_geometry) {
    fresh();
    insert_hard_disk(65536);                        // 65 cylinders of 16 heads and 63 sectors
    bios_post(&m.bios);

    // Expected
    TEST_ASSERT_EQ_U32(hd_table(0x00) | hd_table(0x01) << 8, 65);       // cylinders
    TEST_ASSERT_EQ_U32(hd_table(0x02), 16);                             // heads
    TEST_ASSERT_EQ_U32(hd_table(0x05) | hd_table(0x06) << 8, 0xFFFF);   // no write precompensation
    TEST_ASSERT_EQ_U32(hd_table(0x08), 0x08);                           // more than 8 heads
    TEST_ASSERT_EQ_U32(hd_table(0x0C) | hd_table(0x0D) << 8, 65);       // landing zone
    TEST_ASSERT_EQ_U32(hd_table(0x0E), 63);                             // sectors per track
    u32 count_wrong = 0;
    u8 unused[7] = {0x03, 0x04, 0x07, 0x09, 0x0A, 0x0B, 0x0F};
    for(u8 i=0; i<7; i++)
        if(hd_table(unused[i]) != 0x00) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    eject_hard_disk();
}
TEST_CASE(post_table_follows_a_larger_disk) {
    fresh();
    insert_hard_disk(4194304);                      // 2 GiB, 520 cylinders of 128 heads
    bios_post(&m.bios);
    TEST_ASSERT_EQ_U32(hd_table(0x00) | hd_table(0x01) << 8, 520);
    TEST_ASSERT_EQ_U32(hd_table(0x02), 128);
    TEST_ASSERT_EQ_U32(hd_table(0x0E), 63);
    eject_hard_disk();
}
TEST_CASE(post_leaves_the_diskette_table_beside_it) {
    fresh();
    insert_hard_disk(65536);
    bios_post(&m.bios);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, 0x1E * 4), BIOS_DISKETTE_TABLE);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, BIOS_ROM_BASE + BIOS_DISKETTE_TABLE + 8), 0xF6);
    eject_hard_disk();
}
TEST_CASE(post_fills_the_data_area) {
    fresh();
    bios_post(&m.bios);
    u16 equipment = bios_bda_read16(&m.bios, BDA_EQUIPMENT);
    TEST_ASSERT(equipment & 0x0001);                                    // diskette drive installed
    TEST_ASSERT_EQ_U32(equipment & 0x0030, 0x0020);                     // 80x25 colour
    TEST_ASSERT_EQ_U32(equipment & 0x00C0, 0x0000);                     // one drive
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_MEMORY_KB), m.bios.base_mem_kb);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_EBDA_SEGMENT), BIOS_EBDA_SEGMENT);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_MODE), 0x03);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_VIDEO_COLS), 80);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_ROWS), 24);    // rows - 1
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_PAGE), 0);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_CRTC_BASE), 0x3D4);
    // keyboard buffer empty, pointing at its first slot
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_KBD_BUF_HEAD), BDA_KBD_BUFFER);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_KBD_BUF_TAIL), BDA_KBD_BUFFER);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_KBD_FLAGS1), 0);
    TEST_ASSERT_EQ_U32(ticks(), 0);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_TIMER_OVERFLOW), 0);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_TIMEOUT), 0);
}
TEST_CASE(post_programs_the_pic_and_pit) {
    fresh();
    bios_post(&m.bios);
    // master: ICW1, vector base 08h, slave on IRQ2, 8086 mode, then the mask
    TEST_ASSERT_EQ_U32(nth_write(0x20, 0), 0x11);
    TEST_ASSERT_EQ_U32(nth_write(0x21, 0), 0x08);
    TEST_ASSERT_EQ_U32(nth_write(0x21, 1), 0x04);
    TEST_ASSERT_EQ_U32(nth_write(0x21, 2), 0x01);
    TEST_ASSERT(nth_write(0x21, 3) >= 0);
    TEST_ASSERT_EQ_U32(nth_write(0x21, 3) & 0x43, 0x00);                // IRQ0, IRQ1, IRQ6 unmasked
    // slave: vector base 70h, cascade identity 2
    TEST_ASSERT_EQ_U32(nth_write(0xA0, 0), 0x11);
    TEST_ASSERT_EQ_U32(nth_write(0xA1, 0), 0x70);
    TEST_ASSERT_EQ_U32(nth_write(0xA1, 1), 0x02);
    TEST_ASSERT_EQ_U32(nth_write(0xA1, 2), 0x01);
    // PIT channel 0: low/high access, mode 3, divisor 0 (65536) = 18.2 Hz
    TEST_ASSERT_EQ_U32(nth_write(0x43, 0), 0x36);
    TEST_ASSERT_EQ_U32(writes_to(0x40), 2);
    TEST_ASSERT_EQ_U32(nth_write(0x40, 0), 0x00);
    TEST_ASSERT_EQ_U32(nth_write(0x40, 1), 0x00);
}
TEST_CASE(post_without_a_disk_reports_and_halts) {
    fresh();
    bios_post(&m.bios);
    TEST_ASSERT(m.cpu.halted);
    TEST_ASSERT(screen_shows(0, 0, "No bootable device."));
    TEST_ASSERT_EQ_U32(cell(0, 0) >> 8, 0x07);                          // on a cleared grey-on-black screen
    TEST_ASSERT_EQ_U32(cell(24, 79), BLANK);
    TEST_ASSERT_EQ_U32(cursor(), 0x0100);                               // the message ended with CR LF
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C00), 0x00);                // nothing was loaded
}
TEST_CASE(post_boots_the_floppy) {
    fresh();
    insert_disk(SIZE_144M, true);
    bios_post(&m.bios);
    TEST_ASSERT(!m.cpu.halted);
    // sector 0 is at 0000:7C00, signature included
    for(u32 i = 0; i < 510; i++)
        if(mem_read8(&m.mem, 0x7C00 + i) != pattern(0, i)) {
            TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C00 + i), pattern(0, i));
            break;
        }
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, 0x7DFE), BIOS_BOOT_SIGNATURE);
    // the CPU is handed over: CS:IP = 0000:7C00, DL = boot drive, interrupts on
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_CS].selector, BIOS_BOOT_SEGMENT);
    TEST_ASSERT_EQ_U32(m.cpu.eip, BIOS_BOOT_OFFSET);
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x00);
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_SS].selector, 0x0000);
    TEST_ASSERT(get16(REG_ESP) != 0);
    TEST_ASSERT(flag(EFLAGS_IF));
    eject_disk();
}
TEST_CASE(post_refuses_a_disk_without_signature) {
    fresh();
    insert_disk(SIZE_144M, false);
    bios_post(&m.bios);
    TEST_ASSERT(m.cpu.halted);
    TEST_ASSERT(screen_shows(0, 0, "No bootable device."));
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C01), 0x00);                // checked before copying
    eject_disk();
}

/* ---------------------------------------------------------------- trap mechanism and helpers */

TEST_CASE(trap_returns_to_the_caller) {
    fresh_ready();
    TEST_ASSERT(call(BIOS_INT_MEMSIZE));
    TEST_ASSERT_EQ_U32(stub, m.bios.entry_points[BIOS_INT_MEMSIZE]);
    TEST_ASSERT(at_caller());                       // CS:IP and SP as before the INT
    TEST_ASSERT(flag(EFLAGS_IF));                   // the caller's flags came back
    TEST_ASSERT_EQ_U32(m.bios.trap_count, 1);
    TEST_ASSERT_EQ_U32(m.bios.services_handled, 1);
    TEST_ASSERT_EQ_U32(m.bios.services_unhandled, 0);
}
TEST_CASE(unhandled_vector_changes_nothing) {
    fresh_ready();
    set32(REG_EAX, 0x11224C00);
    set32(REG_EBX, 0x33445566);
    set32(REG_ECX, 0x778899AA);
    set32(REG_EDX, 0xBBCCDDEE);
    set_flag(EFLAGS_CF | EFLAGS_ZF, true);
    TEST_ASSERT(call(0x21));                        // DOS: nobody home
    TEST_ASSERT_EQ_U32(stub, m.bios.entry_points[BIOS_INT_UNHANDLED]);
    TEST_ASSERT(at_caller());
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0x11224C00);
    TEST_ASSERT_EQ_U32(get32(REG_EBX), 0x33445566);
    TEST_ASSERT_EQ_U32(get32(REG_ECX), 0x778899AA);
    TEST_ASSERT_EQ_U32(get32(REG_EDX), 0xBBCCDDEE);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT(flag(EFLAGS_ZF));
    TEST_ASSERT_EQ_U32(m.bios.services_unhandled, 1);
    TEST_ASSERT_EQ_U32(m.bios.services_handled, 0);
    TEST_ASSERT_EQ_U32(eoi_count(), 0);
}
/* true if the CPU is halted on the stub of vector with the faulting frame still on the stack */
static bool parked_on(u8 vector) {
    return m.cpu.halted && pc() == m.bios.entry_points[vector] && get16(REG_ESP) == CALLER_SP - 6;
}
TEST_CASE(divide_error_reports_and_halts) {
    fresh_ready();
    set32(REG_EAX, 0x12345678);
    TEST_ASSERT(call(BIOS_INT_DIVIDE));
    // Expected
    TEST_ASSERT(m.cpu.halted);
    TEST_ASSERT_EQ_U32(pc(), m.bios.entry_points[BIOS_INT_DIVIDE]);     // no return to the faulting instruction
    TEST_ASSERT_EQ_U32(get16(REG_ESP), CALLER_SP - 6);                  // its frame is still there
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, (CALLER_SS << 4) + CALLER_SP - 6), CALLER_IP);
    TEST_ASSERT(!flag(EFLAGS_IF));                                      // so no tick can wake it
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0x12345678);
    TEST_ASSERT_EQ_U32(m.bios.services_unhandled, 0);                   // its own stub, not the catch-all
    TEST_ASSERT_EQ_U32(writes_to(0x20), 0);                             // a fault never talks to the PIC
}
TEST_CASE(fault_stays_parked_when_trapped_again) {
    fresh_ready();
    call(BIOS_INT_DIVIDE);
    bios_trap(&m.bios, pc());
    bios_trap(&m.bios, pc());
    // Expected
    TEST_ASSERT(parked_on(BIOS_INT_DIVIDE));
}
TEST_CASE(invalid_opcode_and_no_fpu_halt_too) {
    u8 vectors[2] = {BIOS_INT_INVALID_OP, BIOS_INT_NO_FPU};
    int count_wrong = 0;
    for(u8 i=0; i<2; i++) {
        fresh_ready();
        call(vectors[i]);
        if(!parked_on(vectors[i])) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(traps_and_bound_still_return) {
    fresh_ready();
    u8 vectors[5] = {0x01, 0x02, 0x03, 0x04, 0x05}; // single step, NMI, breakpoint, overflow, BOUND
    int count_wrong = 0;
    for(u8 i=0; i<5; i++) {
        call(vectors[i]);
        if(stub != m.bios.entry_points[BIOS_INT_UNHANDLED]) count_wrong++;
        if(!at_caller() || m.cpu.halted) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(m.bios.services_unhandled, 5);
}
TEST_CASE(irq5_in_service_is_masked_and_acknowledged) {
    fresh_ready();
    // Initial values
    pic_isr  = 0x20;                                // IRQ5 is being serviced
    pic_mask = 0x98;                                // the guest had unmasked it
    TEST_ASSERT(call(BIOS_INT_IRQ5));
    // Expected
    TEST_ASSERT(!m.cpu.halted);                     // an interrupt, not general protection
    TEST_ASSERT(at_caller());
    TEST_ASSERT_EQ_U32(writes_to(0x21), 1);
    TEST_ASSERT_EQ_U32(nth_write(0x21, 0), 0xB8);   // IRQ5 masked, the rest as it was
    TEST_ASSERT_EQ_U32(nth_write(0x20, 2), 0x65);   // specific end-of-interrupt for line 5
    TEST_ASSERT_EQ_U32(eoi_count(), 0);             // never the non-specific one
}
TEST_CASE(unexpected_irq_masks_only_its_own_line) {
    u8 lines[4] = {3, 4, 5, 7};
    int count_wrong = 0;
    for(u8 i=0; i<4; i++) {
        fresh_ready();
        pic_isr  = 0xFF;                            // every line in service
        pic_mask = 0x00;
        call(0x08 + lines[i]);
        if(nth_write(0x21, 0) != (1 << lines[i])) count_wrong++;
        if(nth_write(0x20, 2) != (0x60 | lines[i])) count_wrong++;
        if(!at_caller() || m.cpu.halted) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(vector_0d_without_irq5_is_a_fault) {
    fresh_ready();
    pic_isr = 0x00;
    TEST_ASSERT(call(BIOS_INT_IRQ5));
    // Expected
    TEST_ASSERT(parked_on(BIOS_INT_IRQ5));          // general protection
    TEST_ASSERT_EQ_U32(writes_to(0x21), 0);         // the mask is not touched
    TEST_ASSERT_EQ_U32(writes_to(0x20), 2);         // only the two that read the register
}
TEST_CASE(vector_0c_without_irq4_is_a_fault) {
    fresh_ready();
    pic_isr = 0x22;                                 // other lines in service do not count
    TEST_ASSERT(call(BIOS_INT_IRQ4));
    // Expected
    TEST_ASSERT(parked_on(BIOS_INT_IRQ4));          // stack fault
    TEST_ASSERT_EQ_U32(writes_to(0x21), 0);
}
TEST_CASE(spurious_irq_sends_no_eoi) {
    u8 vectors[2] = {BIOS_INT_IRQ3, BIOS_INT_IRQ7};
    int count_wrong = 0;
    for(u8 i=0; i<2; i++) {
        fresh_ready();
        pic_isr = 0x02;                             // the keyboard handler is in service, this line is not
        call(vectors[i]);
        if(!at_caller() || m.cpu.halted) count_wrong++;
        if(writes_to(0x20) != 2) count_wrong++;     // nothing that could end the keyboard interrupt
        if(writes_to(0x21) != 0) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(in_service_read_restores_the_request_register) {
    fresh_ready();
    call(BIOS_INT_IRQ7);
    // Expected
    TEST_ASSERT_EQ_U32(nth_write(0x20, 0), 0x0B);   // port 20h reads the in-service register
    TEST_ASSERT_EQ_U32(nth_write(0x20, 1), 0x0A);   // and then the request register again
}
TEST_CASE(cascade_and_slave_vectors_reach_the_catch_all) {
    fresh_ready();
    u16 catch_all = m.bios.entry_points[BIOS_INT_UNHANDLED] - BIOS_ROM_BASE;
    int count_wrong = 0;
    if(mem_read16(&m.mem, 0x0A * 4) != catch_all) count_wrong++;        // IRQ2 only carries the slave
    for(u16 v=0x70; v<=0x77; v++) {
        if(v == BIOS_INT_MOUSE_IRQ12) continue;                         // the mouse has a service of its own
        if(mem_read16(&m.mem, v * 4) != catch_all) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    u16 mouse = m.bios.entry_points[BIOS_INT_MOUSE_IRQ12] - BIOS_ROM_BASE;
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, BIOS_INT_MOUSE_IRQ12 * 4), mouse);
}
TEST_CASE(carry_and_zero_live_in_the_stacked_flags) {
    fresh_ready();
    // inside a handler: the frame is on the stack, the live flags are not what the caller will see
    cpu_deliver_real_mode(&m.cpu, BIOS_INT_SYSTEM);
    bios_set_carry(&m.cpu, true);
    bios_set_zero(&m.cpu, true);
    u32 frame = m.cpu.seg[SEG_SS].base + get16(REG_ESP);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, frame + 4) & (EFLAGS_CF | EFLAGS_ZF), EFLAGS_CF | EFLAGS_ZF);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, frame + 0), CALLER_IP);       // return address untouched
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, frame + 2), CALLER_CS);
    cpu_iret(&m.cpu, SIZE_WORD);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT(flag(EFLAGS_ZF));
    TEST_ASSERT(flag(EFLAGS_IF));                   // other bits are left alone

    // and each can be cleared on its own
    cpu_deliver_real_mode(&m.cpu, BIOS_INT_SYSTEM);
    bios_set_carry(&m.cpu, false);
    cpu_iret(&m.cpu, SIZE_WORD);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(flag(EFLAGS_ZF));
    cpu_deliver_real_mode(&m.cpu, BIOS_INT_SYSTEM);
    bios_set_zero(&m.cpu, false);
    cpu_iret(&m.cpu, SIZE_WORD);
    TEST_ASSERT(!flag(EFLAGS_ZF));
    TEST_ASSERT(at_caller());
}
TEST_CASE(bda_helpers_address_0040_0000) {
    fresh_ready();
    bios_bda_write32(&m.bios, BDA_TIMER_TICKS, 0x11223344);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x46C), 0x44);                 // little-endian at 0040:006C
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x46F), 0x11);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_TIMER_TICKS), 0x3344);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_TIMER_TICKS + 2), 0x1122);
    bios_bda_write16(&m.bios, BDA_EQUIPMENT, 0xBEEF);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, 0x410), 0xBEEF);
    bios_bda_write8(&m.bios, BDA_VIDEO_MODE, 0x5A);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_MODE), 0x5A);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x449), 0x5A);
}

/* ---------------------------------------------------------------- INT 11h, 12h, 15h */

TEST_CASE(int11_returns_the_equipment_word) {
    fresh_ready();
    set_flag(EFLAGS_CF, true);
    TEST_ASSERT(call(BIOS_INT_EQUIPMENT));
    TEST_ASSERT_EQ_U32(get16(REG_EAX), bios_bda_read16(&m.bios, BDA_EQUIPMENT));
    TEST_ASSERT(get16(REG_EAX) & 0x0001);
    TEST_ASSERT(flag(EFLAGS_CF));                   // no error reporting: flags pass through
    // the BDA is the source of truth
    bios_bda_write16(&m.bios, BDA_EQUIPMENT, 0x4227);
    call(BIOS_INT_EQUIPMENT);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x4227);
    TEST_ASSERT(at_caller());
}
TEST_CASE(int12_returns_conventional_memory) {
    fresh_ready();
    TEST_ASSERT(call(BIOS_INT_MEMSIZE));
    TEST_ASSERT_EQ_U32(get16(REG_EAX), m.bios.base_mem_kb);
    TEST_ASSERT_EQ_U32((u32) get16(REG_EAX) * 1024, (u32) BIOS_EBDA_SEGMENT << 4);
    // a guest that lowers the BDA value to reserve memory sees its own number
    bios_bda_write16(&m.bios, BDA_MEMORY_KB, 600);
    call(BIOS_INT_MEMSIZE);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 600);
}
TEST_CASE(int15_88_reports_extended_memory) {
    fresh_ready();
    set_flag(EFLAGS_CF, true);
    set8(REG_AH, 0x88);
    TEST_ASSERT(call(BIOS_INT_SYSTEM));
    TEST_ASSERT_EQ_U32(get16(REG_EAX), EXT_KB);     // 31744 KiB above 1 MiB
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(at_caller());
}
TEST_CASE(int15_e801_splits_at_16_mib) {
    fresh_ready();
    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0xE801);
    TEST_ASSERT(call(BIOS_INT_SYSTEM));
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x3C00);     // 15 MiB between 1 MiB and 16 MiB, in KiB
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x3C00);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x0100);     // 16 MiB above 16 MiB, in 64 KiB blocks
    TEST_ASSERT_EQ_U32(get16(REG_EDX), 0x0100);
}
TEST_CASE(int15_e820_walks_the_memory_map) {
    fresh_ready();
    const u32 buffer = 0x50010;                     // 5000:0010
    u32 index = 0;
    u8  seen = 0;
    do {
        for(u32 i = 0; i < 32; i++)
            mem_write8(&m.mem, buffer + i, 0xCC);
        segment_load_real_mode(&m.cpu, SEG_ES, 0x5000);
        set16(REG_EDI, 0x0010);
        set32(REG_EAX, 0x0000E820);
        set32(REG_EDX, BIOS_E820_SIGNATURE);
        set32(REG_EBX, index);
        set32(REG_ECX, 24);                         // a bigger buffer still gets 20 bytes
        set_flag(EFLAGS_CF, true);
        TEST_ASSERT(call(BIOS_INT_SYSTEM));
        TEST_ASSERT(!flag(EFLAGS_CF));
        TEST_ASSERT_EQ_U32(get32(REG_EAX), BIOS_E820_SIGNATURE);
        TEST_ASSERT_EQ_U32(get32(REG_ECX), 20);
        if(flag(EFLAGS_CF) || seen >= m.bios.e820_count) break;

        const E820Entry *e = &m.bios.e820[seen];
        TEST_ASSERT_EQ_U32(mem_read32(&m.mem, buffer +  0), (u32) e->base);
        TEST_ASSERT_EQ_U32(mem_read32(&m.mem, buffer +  4), (u32) (e->base >> 32));
        TEST_ASSERT_EQ_U32(mem_read32(&m.mem, buffer +  8), (u32) e->length);
        TEST_ASSERT_EQ_U32(mem_read32(&m.mem, buffer + 12), (u32) (e->length >> 32));
        TEST_ASSERT_EQ_U32(mem_read32(&m.mem, buffer + 16), e->type);
        TEST_ASSERT_EQ_U32(mem_read8(&m.mem, buffer + 20), 0xCC);       // exactly 20 bytes, no struct padding
        seen++;
        index = get32(REG_EBX);
    } while(index != 0);
    TEST_ASSERT_EQ_U32(seen, m.bios.e820_count);    // EBX = 0 came back with the last entry, not before
    TEST_ASSERT(at_caller());
}
TEST_CASE(int15_e820_rejects_bad_requests) {
    fresh_ready();
    segment_load_real_mode(&m.cpu, SEG_ES, 0x5000);
    // wrong signature
    set32(REG_EAX, 0xE820);
    set32(REG_EDX, 0x12345678);
    set32(REG_EBX, 0);
    set32(REG_ECX, 20);
    call(BIOS_INT_SYSTEM);
    TEST_ASSERT(flag(EFLAGS_CF));
    // entry past the end of the map
    set_flag(EFLAGS_CF, false);
    set32(REG_EAX, 0xE820);
    set32(REG_EDX, BIOS_E820_SIGNATURE);
    set32(REG_EBX, m.bios.e820_count);
    set32(REG_ECX, 20);
    call(BIOS_INT_SYSTEM);
    TEST_ASSERT(flag(EFLAGS_CF));
    // buffer too small for one entry: nothing is written
    mem_write8(&m.mem, 0x50000, 0xCC);
    set_flag(EFLAGS_CF, false);
    set32(REG_EAX, 0xE820);
    set32(REG_EDX, BIOS_E820_SIGNATURE);
    set32(REG_EBX, 0);
    set32(REG_ECX, 19);
    set16(REG_EDI, 0);
    call(BIOS_INT_SYSTEM);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x50000), 0xCC);
}
TEST_CASE(int15_24xx_controls_the_a20_gate) {
    fresh_ready();
    mem_set_a20(&m.mem, false);
    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x2401);                         // enable
    TEST_ASSERT(call(BIOS_INT_SYSTEM));
    TEST_ASSERT(mem_get_a20(&m.mem));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT(!flag(EFLAGS_CF));

    set16(REG_EAX, 0x2402);                         // query
    call(BIOS_INT_SYSTEM);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);
    TEST_ASSERT(!flag(EFLAGS_CF));

    set16(REG_EAX, 0x2400);                         // disable
    call(BIOS_INT_SYSTEM);
    TEST_ASSERT(!mem_get_a20(&m.mem));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);

    set16(REG_EAX, 0x2402);
    call(BIOS_INT_SYSTEM);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0);
}
TEST_CASE(int15_wait_and_unknown_functions) {
    fresh_ready();
    // 86h wait: returns at once, no error
    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x8600);
    set16(REG_ECX, 0x000F);
    set16(REG_EDX, 0x4240);
    TEST_ASSERT(call(BIOS_INT_SYSTEM));
    TEST_ASSERT(!flag(EFLAGS_CF));
    // anything else: AH = 86h, CF set, so the caller falls back to another method
    set16(REG_EAX, 0x5300);                         // APM installation check
    call(BIOS_INT_SYSTEM);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x86);
    TEST_ASSERT(at_caller());
}

/* ---------------------------------------------------------------- INT 10h */

TEST_CASE(teletype_prints_and_advances) {
    fresh_ready();
    poke_cell(0, 1, 0x4E20);                        // a cell with its own colours
    set16(REG_EAX, 0x0E00 | 'A');
    set8(REG_BL, 0x1F);                             // ignored in text mode
    TEST_ASSERT(call(BIOS_INT_VIDEO));
    TEST_ASSERT_EQ_U32(cell(0, 0), 0x0741);         // character written, attribute kept
    TEST_ASSERT_EQ_U32(cursor(), 0x0001);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 1);           // hardware cursor follows
    set16(REG_EAX, 0x0E00 | 'B');
    call(BIOS_INT_VIDEO);
    TEST_ASSERT_EQ_U32(cell(0, 1), 0x4E42);
    TEST_ASSERT_EQ_U32(cursor(), 0x0002);
    TEST_ASSERT_EQ_U32(cell(0, 2), BLANK);
    TEST_ASSERT(at_caller());
}
TEST_CASE(teletype_control_codes_move_the_cursor) {
    fresh_ready();
    place_cursor(3, 10);
    bios_teletype(&m.bios, 0x0D, 0x07);             // CR: column 0, same row
    TEST_ASSERT_EQ_U32(cursor(), 0x0300);
    bios_teletype(&m.bios, 0x0A, 0x07);             // LF: next row, same column
    TEST_ASSERT_EQ_U32(cursor(), 0x0400);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 4 * 80);
    bios_teletype(&m.bios, 0x08, 0x07);             // BS at column 0: stays
    TEST_ASSERT_EQ_U32(cursor(), 0x0400);
    place_cursor(4, 7);
    bios_teletype(&m.bios, 0x08, 0x07);             // BS: one left, erases nothing
    TEST_ASSERT_EQ_U32(cursor(), 0x0406);
    bios_teletype(&m.bios, 0x07, 0x07);             // BEL: nothing
    TEST_ASSERT_EQ_U32(cursor(), 0x0406);
    place_cursor(4, 79);
    bios_teletype(&m.bios, 'x', 0x07);              // last column wraps to the next row
    TEST_ASSERT_EQ_U32(cell(4, 79) & 0xFF, 'x');
    TEST_ASSERT_EQ_U32(cursor(), 0x0500);
    // none of the control codes drew anything
    for(u8 col = 0; col < 79; col++)
        if(cell(4, col) != BLANK || cell(3, col) != BLANK) {
            TEST_ASSERT_EQ_U32(cell(4, col), BLANK);
            TEST_ASSERT_EQ_U32(cell(3, col), BLANK);
            break;
        }
}
TEST_CASE(teletype_scrolls_at_the_bottom) {
    fresh_ready();
    poke_cell(0, 0, 0x0758);                        // 'X' on the top row: scrolled away
    poke_cell(1, 0, 0x1F4D);                        // 'M' on row 1: ends on row 0, colours included
    poke_cell(24, 5, 0x2E51);                       // 'Q' on the last row: ends on row 23
    place_cursor(24, 79);
    set16(REG_EAX, 0x0E00 | 'Z');
    TEST_ASSERT(call(BIOS_INT_VIDEO));
    TEST_ASSERT_EQ_U32(cell(0, 0), 0x1F4D);
    TEST_ASSERT_EQ_U32(cell(23, 5), 0x2E51);
    TEST_ASSERT_EQ_U32(cell(23, 79), 0x075A);       // the 'Z' itself moved up with its row
    for(u8 col = 0; col < 80; col++)
        if(cell(24, col) != BLANK) {
            TEST_ASSERT_EQ_U32(cell(24, col), BLANK);
            break;
        }
    TEST_ASSERT_EQ_U32(cursor(), 0x1800);           // row 24, column 0
    TEST_ASSERT_EQ_U32(crtc_cursor(), 24 * 80);

    // a line feed on the last row scrolls as well
    poke_cell(24, 3, 0x0731);
    bios_teletype(&m.bios, 0x0A, 0x07);
    TEST_ASSERT_EQ_U32(cell(23, 3), 0x0731);
    TEST_ASSERT_EQ_U32(cell(22, 79), 0x075A);
    TEST_ASSERT_EQ_U32(cursor(), 0x1800);
}
TEST_CASE(int10_02_03_cursor_position_round_trip) {
    fresh_ready();
    set8(REG_AH, 0x02);
    set8(REG_BH, 0);
    set8(REG_DH, 5);
    set8(REG_DL, 10);
    TEST_ASSERT(call(BIOS_INT_VIDEO));
    TEST_ASSERT_EQ_U32(cursor(), 0x050A);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 5 * 80 + 10);

    set32(REG_ECX, 0);
    set32(REG_EDX, 0);
    set8(REG_AH, 0x03);
    set8(REG_BH, 0);
    call(BIOS_INT_VIDEO);
    TEST_ASSERT_EQ_U32(get16(REG_EDX), 0x050A);     // DH = row, DL = column
    TEST_ASSERT_EQ_U32(get16(REG_ECX), bios_bda_read16(&m.bios, BDA_CURSOR_SHAPE));

    // a position off the screen is ignored
    set8(REG_AH, 0x02);
    set8(REG_DH, 25);
    set8(REG_DL, 0);
    call(BIOS_INT_VIDEO);
    TEST_ASSERT_EQ_U32(cursor(), 0x050A);

    // another page keeps its own position and does not move the hardware cursor
    set8(REG_AH, 0x02);
    set8(REG_BH, 1);
    set8(REG_DH, 9);
    set8(REG_DL, 9);
    call(BIOS_INT_VIDEO);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_CURSOR_POS + 2), 0x0909);
    TEST_ASSERT_EQ_U32(cursor(), 0x050A);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 5 * 80 + 10);
}
TEST_CASE(int10_01_sets_the_cursor_shape) {
    fresh_ready();
    set8(REG_AH, 0x01);
    set8(REG_CH, 0x0B);
    set8(REG_CL, 0x0C);
    TEST_ASSERT(call(BIOS_INT_VIDEO));
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_CURSOR_SHAPE), 0x0B0C);
    TEST_ASSERT_EQ_U32(crtc[0x0A], 0x0B);           // cursor start scan line
    TEST_ASSERT_EQ_U32(crtc[0x0B], 0x0C);           // cursor end scan line
    set32(REG_ECX, 0);
    set8(REG_AH, 0x03);
    set8(REG_BH, 0);
    call(BIOS_INT_VIDEO);
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x0B0C);     // CH = start, CL = end
}
TEST_CASE(int10_09_writes_character_and_attribute) {
    fresh_ready();
    place_cursor(2, 4);
    set8(REG_AH, 0x09);
    set8(REG_AL, 'x');
    set8(REG_BH, 0);
    set8(REG_BL, 0x1F);
    set16(REG_ECX, 3);
    TEST_ASSERT(call(BIOS_INT_VIDEO));
    TEST_ASSERT_EQ_U32(cell(2, 3), BLANK);
    TEST_ASSERT_EQ_U32(cell(2, 4), 0x1F78);
    TEST_ASSERT_EQ_U32(cell(2, 5), 0x1F78);
    TEST_ASSERT_EQ_U32(cell(2, 6), 0x1F78);
    TEST_ASSERT_EQ_U32(cell(2, 7), BLANK);
    TEST_ASSERT_EQ_U32(cursor(), 0x0204);           // the cursor does not move

    // control codes are drawn, not obeyed
    set8(REG_AH, 0x09);
    set8(REG_AL, 0x0D);
    set16(REG_ECX, 1);
    call(BIOS_INT_VIDEO);
    TEST_ASSERT_EQ_U32(cell(2, 4), 0x1F0D);
    TEST_ASSERT_EQ_U32(cursor(), 0x0204);
}
TEST_CASE(int10_00_sets_mode_3_and_clears) {
    fresh_ready();
    poke_cell(0, 0, 0x4141);
    poke_cell(24, 79, 0x4242);
    place_cursor(7, 7);
    set16(REG_EAX, 0x0003);
    TEST_ASSERT(call(BIOS_INT_VIDEO));
    TEST_ASSERT_EQ_U32(cell(0, 0), BLANK);
    TEST_ASSERT_EQ_U32(cell(24, 79), BLANK);
    TEST_ASSERT_EQ_U32(cursor(), 0x0000);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 0);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_MODE), 0x03);

    // bit 7 of AL: change mode without clearing
    poke_cell(1, 1, 0x4343);
    set16(REG_EAX, 0x0083);
    call(BIOS_INT_VIDEO);
    TEST_ASSERT_EQ_U32(cell(1, 1), 0x4343);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_MODE), 0x03);

    // 0Fh reports it: AL = mode, AH = columns, BH = page
    set32(REG_EAX, 0x0F00);
    set8(REG_BH, 0x55);
    call(BIOS_INT_VIDEO);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0x03);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 80);
    TEST_ASSERT_EQ_U32(get8(REG_BH), 0);
    TEST_ASSERT(at_caller());
}
/* the value fill_screen gives a cell: row in the attribute byte, column in the character byte */
static u16 filled(u8 row, u8 col) {
    return ((u16) row << 8) | col;
}
/* give every cell of page 0 its own value, so a moved or missed cell shows */
static void fill_screen(void) {
    for(u8 row=0; row<25; row++)
        for(u8 col=0; col<80; col++)
            poke_cell(row, col, filled(row, col));
}
/* INT 10h AH=06h or 07h on the window top,left to bottom,right */
static bool scroll(u8 function, u8 lines, u8 attr, u8 top, u8 left, u8 bottom, u8 right) {
    set8(REG_AH, function);
    set8(REG_AL, lines);
    set8(REG_BH, attr);
    set8(REG_CH, top);
    set8(REG_CL, left);
    set8(REG_DH, bottom);
    set8(REG_DL, right);
    return call(BIOS_INT_VIDEO);
}
/* number of page 0 cells outside the window that no longer hold their fill_screen value */
static u16 changed_outside(u8 top, u8 left, u8 bottom, u8 right) {
    u16 count_wrong = 0;
    for(u8 row=0; row<25; row++)
        for(u8 col=0; col<80; col++) {
            bool inside = row >= top && row <= bottom && col >= left && col <= right;
            if(!inside && cell(row, col) != filled(row, col)) count_wrong++;
        }
    return count_wrong;
}
TEST_CASE(int10_06_al_0_clears_the_whole_window) {
    fresh_ready();
    fill_screen();
    u16 count_wrong = 0;

    // Initial values
    TEST_ASSERT(scroll(0x06, 0, 0x1F, 0, 0, 24, 79));

    // Expected: every cell is a space in the caller's attribute
    for(u8 row=0; row<25; row++)
        for(u8 col=0; col<80; col++)
            if(cell(row, col) != 0x1F20) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT(at_caller());
}
TEST_CASE(int10_06_moves_rows_up_and_blanks_the_bottom) {
    fresh_ready();
    fill_screen();
    u16 count_wrong = 0;

    // Initial values: rows 5-9, columns 10-20, two lines
    TEST_ASSERT(scroll(0x06, 2, 0x1F, 5, 10, 9, 20));

    // Expected: rows 5-7 hold what was two rows below, rows 8-9 are blank
    for(u8 col=10; col<=20; col++) {
        for(u8 row=5; row<=7; row++)
            if(cell(row, col) != filled(row + 2, col)) count_wrong++;
        for(u8 row=8; row<=9; row++)
            if(cell(row, col) != 0x1F20) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int10_06_leaves_cells_outside_the_window) {
    fresh_ready();
    fill_screen();
    scroll(0x06, 2, 0x1F, 5, 10, 9, 20);
    TEST_ASSERT_EQ_U32(changed_outside(5, 10, 9, 20), 0);
    TEST_ASSERT_EQ_U32(cell(4, 10), filled(4, 10));     // above the top-left corner
    TEST_ASSERT_EQ_U32(cell(5, 9), filled(5, 9));       // left of it
    TEST_ASSERT_EQ_U32(cell(10, 20), filled(10, 20));   // below the bottom-right corner
    TEST_ASSERT_EQ_U32(cell(9, 21), filled(9, 21));     // right of it
}
TEST_CASE(int10_07_moves_rows_down_and_blanks_the_top) {
    fresh_ready();
    fill_screen();
    u16 count_wrong = 0;

    // Initial values: rows 5-9, columns 10-20, two lines
    TEST_ASSERT(scroll(0x07, 2, 0x4E, 5, 10, 9, 20));

    // Expected: rows 7-9 hold what was two rows above, rows 5-6 are blank
    for(u8 col=10; col<=20; col++) {
        for(u8 row=7; row<=9; row++)
            if(cell(row, col) != filled(row - 2, col)) count_wrong++;
        for(u8 row=5; row<=6; row++)
            if(cell(row, col) != 0x4E20) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int10_07_leaves_cells_outside_the_window) {
    fresh_ready();
    fill_screen();
    scroll(0x07, 2, 0x4E, 5, 10, 9, 20);
    TEST_ASSERT_EQ_U32(changed_outside(5, 10, 9, 20), 0);
    TEST_ASSERT_EQ_U32(cell(4, 10), filled(4, 10));     // above the top-left corner
    TEST_ASSERT_EQ_U32(cell(10, 20), filled(10, 20));   // below the bottom-right corner
}
TEST_CASE(int10_07_full_screen_stays_on_the_page) {
    fresh_ready();
    fill_screen();
    poke_cell(25, 0, 0x5A5A);                           // first cell past the last row

    scroll(0x07, 1, 0x07, 0, 0, 24, 79);

    // Expected: row 0 blank, row 24 holds old row 23, nothing written below the screen
    TEST_ASSERT_EQ_U32(cell(0, 0), BLANK);
    TEST_ASSERT_EQ_U32(cell(1, 0), filled(0, 0));
    TEST_ASSERT_EQ_U32(cell(24, 79), filled(23, 79));
    TEST_ASSERT_EQ_U32(cell(25, 0), 0x5A5A);
}
TEST_CASE(int10_06_07_count_of_the_height_or_more_clears) {
    fresh_ready();
    u16 count_wrong = 0;

    // the window is 5 rows high
    u8 function[4] = {0x06, 0x06, 0x07, 0x07};
    u8 lines[4] = {5, 200, 5, 200};
    for(u8 i=0; i<4; i++) {
        fill_screen();
        scroll(function[i], lines[i], 0x1F, 5, 10, 9, 20);
        for(u8 row=5; row<=9; row++)
            for(u8 col=10; col<=20; col++)
                if(cell(row, col) != 0x1F20) count_wrong++;
        count_wrong += changed_outside(5, 10, 9, 20);
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int10_06_clamps_a_corner_past_the_screen) {
    fresh_ready();
    fill_screen();
    poke_cell(25, 78, 0x5A5A);                          // below the last row
    poke_cell(25, 79, 0x5A5A);

    // Initial values: bottom row and right column are both FFh
    TEST_ASSERT(scroll(0x06, 1, 0x1F, 23, 78, 0xFF, 0xFF));

    // Expected: the window is rows 23-24, columns 78-79
    TEST_ASSERT_EQ_U32(cell(23, 78), filled(24, 78));
    TEST_ASSERT_EQ_U32(cell(23, 79), filled(24, 79));
    TEST_ASSERT_EQ_U32(cell(24, 78), 0x1F20);
    TEST_ASSERT_EQ_U32(cell(24, 79), 0x1F20);
    TEST_ASSERT_EQ_U32(changed_outside(23, 78, 24, 79), 0);
    TEST_ASSERT_EQ_U32(cell(25, 78), 0x5A5A);
    TEST_ASSERT_EQ_U32(cell(25, 79), 0x5A5A);
}
TEST_CASE(int10_06_07_empty_window_changes_nothing) {
    fresh_ready();
    fill_screen();
    u16 count_wrong = 0;

    // top below bottom, left right of right, top off the screen
    u8 top[3] = {9, 5, 25};
    u8 left[3] = {10, 20, 0};
    u8 bottom[3] = {5, 9, 30};
    u8 right[3] = {20, 10, 79};
    for(u8 i=0; i<3; i++) {
        TEST_ASSERT(scroll(0x06, 1, 0x1F, top[i], left[i], bottom[i], right[i]));
        TEST_ASSERT(scroll(0x07, 0, 0x1F, top[i], left[i], bottom[i], right[i]));
        count_wrong += changed_outside(1, 1, 0, 0);     // no window: every cell counts
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int10_06_07_leave_cursor_and_registers) {
    fresh_ready();
    place_cursor(7, 7);
    u16 crtc_before = crtc_cursor();
    set_flag(EFLAGS_CF, true);

    scroll(0x06, 0, 0x1F, 0, 0, 24, 79);

    // Expected: the cursor is where it was, in the data area and in the CRTC
    TEST_ASSERT_EQ_U32(cursor(), 0x0707);
    TEST_ASSERT_EQ_U32(crtc_cursor(), crtc_before);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x0600);
    TEST_ASSERT_EQ_U32(get16(REG_EBX) >> 8, 0x1F);
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x0000);
    TEST_ASSERT_EQ_U32(get16(REG_EDX), 0x184F);

    scroll(0x07, 3, 0x1F, 2, 2, 20, 70);
    TEST_ASSERT_EQ_U32(cursor(), 0x0707);
    TEST_ASSERT_EQ_U32(crtc_cursor(), crtc_before);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x0703);
    TEST_ASSERT(at_caller());
}
TEST_CASE(int10_06_scrolls_the_active_page) {
    fresh_ready();
    fill_screen();
    u32 page1 = TEXT_BASE + 0x1000;
    mem_write16(&m.mem, page1, 0x0741);                 // 'A' at row 0, column 0 of page 1
    mem_write16(&m.mem, page1 + 80 * 2, 0x0742);        // 'B' at row 1, column 0
    bios_bda_write8(&m.bios, BDA_VIDEO_PAGE, 1);

    scroll(0x06, 1, 0x1F, 0, 0, 24, 79);

    // Expected: page 1 moved up one row, page 0 is as it was
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, page1), 0x0742);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, page1 + 24 * 80 * 2), 0x1F20);
    TEST_ASSERT_EQ_U32(changed_outside(1, 1, 0, 0), 0);
}
TEST_CASE(int10_06_does_nothing_in_a_graphics_mode) {
    fresh_ready();
    fill_screen();
    bios_bda_write8(&m.bios, BDA_VIDEO_MODE, 0x13);

    TEST_ASSERT(scroll(0x06, 0, 0x1F, 0, 0, 24, 79));

    // Expected: no character cell is written
    TEST_ASSERT_EQ_U32(changed_outside(1, 1, 0, 0), 0);
}
/* how many of the 4096 font bytes in plane 2 at base differ from the ROM font */
static u32 font_wrong(u32 base) {
    u32 count_wrong = 0;
    for(u32 c=0; c<256; c++)
        for(u32 r=0; r<VGA_FONT_HEIGHT; r++)
            if(m.vga.vram[2][base + c * VGA_FONT_STRIDE + r] != vga_font_8x16[c * VGA_FONT_HEIGHT + r])
                count_wrong++;
    return count_wrong;
}
/* INT 10h AH=11h subfunction al with BH and BL loaded */
static bool chargen(u8 al, u8 bh, u8 bl) {
    set16(REG_EAX, 0x1100 | al);
    set16(REG_EBX, ((u16) bh << 8) | bl);
    return call(BIOS_INT_VIDEO);
}
TEST_CASE(int10_1104_reloads_the_font_over_guest_glyphs) {
    // Initial values
    fresh_ready();
    memset(m.vga.vram[2], 0xAA, VGA_PLANE_SIZE);    // the guest drew its own glyphs
    m.vga.dirty = false;

    TEST_ASSERT(chargen(0x04, 0x00, 0x00));

    // Expected
    TEST_ASSERT_EQ_U32(font_wrong(0), 0);
    TEST_ASSERT(m.vga.dirty);                       // the screen is drawn again
    TEST_ASSERT(at_caller());
}
TEST_CASE(int10_1104_loads_the_block_in_bl) {
    // Initial values
    fresh_ready();
    u32 bases[8] = {0x0000, 0x4000, 0x8000, 0xC000, 0x2000, 0x6000, 0xA000, 0xE000};

    u32 count_wrong = 0;
    for(u8 block=0; block<8; block++) {
        memset(m.vga.vram[2], 0xAA, VGA_PLANE_SIZE);
        chargen(0x04, 0x00, block);
        count_wrong += font_wrong(bases[block]);
        // the other seven blocks keep what they held
        for(u8 other=0; other<8; other++)
            if(other != block && m.vga.vram[2][bases[other] + 'A' * VGA_FONT_STRIDE + 7] != 0xAA)
                count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int10_1104_uses_three_bits_of_bl) {
    // Initial values
    fresh_ready();
    memset(m.vga.vram[2], 0xAA, VGA_PLANE_SIZE);

    TEST_ASSERT(chargen(0x04, 0x00, 0xF9));         // block 1 with the high bits set

    // Expected
    TEST_ASSERT_EQ_U32(font_wrong(0x4000), 0);
    TEST_ASSERT_EQ_U32(m.vga.vram[2]['A' * VGA_FONT_STRIDE + 7], 0xAA);     // block 0 untouched
}
TEST_CASE(int10_1104_leaves_registers_screen_and_bda) {
    // Initial values
    fresh_ready();
    fill_screen();
    place_cursor(5, 9);
    set_flag(EFLAGS_CF, true);
    set16(REG_ECX, 0x1234);
    set16(REG_EDX, 0x5678);
    set32(REG_EBP, 0xCAFE4321);

    TEST_ASSERT(chargen(0x04, 0x00, 0x00));

    // Expected
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x1104);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x0000);
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x1234);
    TEST_ASSERT_EQ_U32(get16(REG_EDX), 0x5678);
    TEST_ASSERT_EQ_U32(get32(REG_EBP), 0xCAFE4321);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(cursor(), 0x0509);
    TEST_ASSERT_EQ_U32(changed_outside(1, 1, 0, 0), 0);                     // no cell is written
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_ROWS), 24);        // loading does not resize the screen
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_CHAR_HEIGHT), 16);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_CURSOR_SHAPE), 0x0607);
}
TEST_CASE(rom_holds_the_font_beside_its_tables) {
    // Initial values
    fresh();

    u32 count_wrong = 0;
    for(u32 i=0; i<256 * VGA_FONT_HEIGHT; i++)
        if(mem_read8(&m.mem, BIOS_ROM_BASE + BIOS_FONT_8X16 + i) != vga_font_8x16[i])
            count_wrong++;

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, BIOS_ROM_BASE + BIOS_FONT_8X16 - 1), 0xFF);       // nothing before it
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, BIOS_ROM_BASE + BIOS_FONT_8X16 + 4096), 0xFF);    // nothing after it
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, BIOS_ROM_BASE + RESET_TARGET), 0xF4);             // reset pad intact
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, BIOS_ROM_BASE + BIOS_STUB_BASE), 0xCF);           // first stub intact
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, BIOS_ROM_BASE + BIOS_DISKETTE_TABLE), 0xAF);      // diskette table intact
}
TEST_CASE(int10_1130_points_at_the_rom_font) {
    // Initial values
    fresh_ready();
    set_flag(EFLAGS_CF, true);
    set16(REG_ECX, 0xFFFF);
    set16(REG_EDX, 0x77FF);
    set32(REG_EBP, 0xCAFE0000);

    TEST_ASSERT(chargen(0x30, 0x06, 0x00));

    // Expected
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_ES].selector, BIOS_ROM_SEGMENT);
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_ES].base, BIOS_ROM_BASE);
    TEST_ASSERT_EQ_U32(get32(REG_EBP), 0xCAFE0000 | BIOS_FONT_8X16);        // only BP is written
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 16);                                 // bytes per character
    TEST_ASSERT_EQ_U32(get8(REG_DL), 24);                                   // rows minus one
    TEST_ASSERT_EQ_U32(get8(REG_DH), 0x77);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x1130);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT(at_caller());

    // the guest finds the glyphs through ES and BP
    u32 font = m.cpu.seg[SEG_ES].base + get16(REG_EBP);
    u32 count_wrong = 0;
    for(u32 i=0; i<256 * VGA_FONT_HEIGHT; i++)
        if(mem_read8(&m.mem, font + i) != vga_font_8x16[i])
            count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int10_1130_reports_the_bda_height_and_rows) {
    // Initial values
    fresh_ready();
    bios_bda_write16(&m.bios, BDA_CHAR_HEIGHT, 8);
    bios_bda_write8(&m.bios, BDA_VIDEO_ROWS, 49);

    TEST_ASSERT(chargen(0x30, 0x06, 0x00));

    // Expected
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 8);
    TEST_ASSERT_EQ_U32(get8(REG_DL), 49);
}
TEST_CASE(int10_1130_unknown_pointer_changes_nothing) {
    // Initial values
    fresh_ready();
    segment_load_real_mode(&m.cpu, SEG_ES, 0x1234);
    u8 pointers[7] = {0x00, 0x01, 0x02, 0x03, 0x05, 0x07, 0xFF};

    u32 count_wrong = 0;
    for(u8 i=0; i<7; i++) {
        set16(REG_ECX, 0xAAAA);
        set16(REG_EDX, 0xBBBB);
        set32(REG_EBP, 0xCCCCDDDD);
        chargen(0x30, pointers[i], 0x00);
        if(m.cpu.seg[SEG_ES].selector != 0x1234 || get32(REG_EBP) != 0xCCCCDDDD)
            count_wrong++;
        if(get16(REG_ECX) != 0xAAAA || get16(REG_EDX) != 0xBBBB)
            count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT(at_caller());
}
TEST_CASE(int10_11_unknown_subfunction_changes_nothing) {
    // Initial values
    fresh_ready();
    fill_screen();
    place_cursor(5, 9);
    memset(m.vga.vram[2], 0xAA, VGA_PLANE_SIZE);
    u8 subfunctions[6] = {0x00, 0x03, 0x14, 0x20, 0x31, 0xFF};

    u32 count_wrong = 0;
    for(u8 i=0; i<6; i++) {
        set16(REG_ECX, 0x1234);
        set16(REG_EDX, 0x5678);
        chargen(subfunctions[i], 0x06, 0x00);
        if(get16(REG_ECX) != 0x1234 || get16(REG_EDX) != 0x5678 || cursor() != 0x0509)
            count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(changed_outside(1, 1, 0, 0), 0);
    TEST_ASSERT_EQ_U32(m.vga.vram[2]['A' * VGA_FONT_STRIDE + 7], 0xAA);     // plane 2 keeps the guest bytes
    TEST_ASSERT(at_caller());
}

/* ---------------------------------------------------------------- INT 10h probes and pages */

#define STRING_AT   0x0700                          // where the write string cases keep their bytes

/* INT 10h with AH and AL, the other registers as the case left them */
static bool video(u8 ah, u8 al) {
    set8(REG_AH, ah);
    set8(REG_AL, al);
    return call(BIOS_INT_VIDEO);
}
/* the cell at row, col of a page */
static u16 page_cell(u8 page, u8 row, u8 col) {
    return mem_read16(&m.mem, TEXT_BASE + (u32) page * 0x1000 + ((u32) row * 80 + col) * 2);
}
/* the BDA cursor of a page, row high byte, column low byte */
static u16 page_cursor(u8 page) {
    return bios_bda_read16(&m.bios, BDA_CURSOR_POS + page * 2);
}
static u16 crtc_start(void) {
    return ((u16) crtc[0x0C] << 8) | crtc[0x0D];
}
/* INT 10h AH=13h on page 0 with n bytes of s copied to guest memory, cx is the character count */
static bool write_string(u8 al, u8 attr, u8 row, u8 col, const char *s, u8 n, u16 cx) {
    for(u8 i=0; i<n; i++)
        mem_write8(&m.mem, STRING_AT + i, (u8) s[i]);
    set8(REG_BH, 0);
    set8(REG_BL, attr);
    set16(REG_ECX, cx);
    set8(REG_DH, row);
    set8(REG_DL, col);
    set16(REG_EBP, STRING_AT);                      // ES is 0000h
    return video(0x13, al);
}
TEST_CASE(post_records_the_mode_control_byte) {
    fresh_ready();
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_MODE_REG), 0x29);  // text, 80 columns, blink
}
TEST_CASE(int10_05_selects_the_page_and_start_address) {
    fresh_ready();
    TEST_ASSERT(video(0x05, 1));

    // Expected: a page is 1000h bytes, which is 800h cells
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_PAGE), 1);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_VIDEO_PAGE_OFF), 0x1000);
    TEST_ASSERT_EQ_U32(crtc_start(), 0x0800);
    video(0x0F, 0);
    TEST_ASSERT_EQ_U32(get8(REG_BH), 1);            // the mode query reports it
    TEST_ASSERT(at_caller());
}
TEST_CASE(int10_05_brings_the_cursor_of_the_new_page) {
    // Initial values
    fresh_ready();
    place_cursor(1, 1);
    set8(REG_BH, 1);
    set8(REG_DH, 2);
    set8(REG_DL, 5);
    video(0x02, 0);                                 // page 1 is hidden, its cursor is only remembered
    TEST_ASSERT_EQ_U32(page_cursor(1), 0x0205);
    TEST_ASSERT_EQ_U32(writes_to(0x3D5), 0);

    // Expected: the hardware cursor counts cells from the start of video memory
    video(0x05, 1);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 0x0800 + 2 * 80 + 5);
    video(0x05, 0);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 1 * 80 + 1);
    TEST_ASSERT_EQ_U32(page_cursor(1), 0x0205);     // each page keeps its own
}
TEST_CASE(int10_05_ignores_a_page_past_7) {
    fresh_ready();
    video(0x05, 3);
    port_log_n = 0;

    video(0x05, 8);

    // Expected
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_PAGE), 3);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_VIDEO_PAGE_OFF), 0x3000);
    TEST_ASSERT_EQ_U32(port_log_n, 0);              // nothing reached the CRTC
}
TEST_CASE(int10_02_on_the_visible_page_adds_its_start) {
    fresh_ready();
    video(0x05, 2);
    set8(REG_BH, 2);
    set8(REG_DH, 3);
    set8(REG_DL, 4);
    video(0x02, 0);
    TEST_ASSERT_EQ_U32(page_cursor(2), 0x0304);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 0x1000 + 3 * 80 + 4);
}
TEST_CASE(teletype_follows_the_visible_page) {
    fresh_ready();
    video(0x05, 1);
    set8(REG_BL, 0x07);
    video(0x0E, 'A');

    // Expected: drawn on page 1, page 0 is as it was
    TEST_ASSERT_EQ_U32(page_cell(1, 0, 0) & 0xFF, 'A');
    TEST_ASSERT_EQ_U32(cell(0, 0), BLANK);
    TEST_ASSERT_EQ_U32(page_cursor(1), 0x0001);
    TEST_ASSERT_EQ_U32(cursor(), 0x0000);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 0x0800 + 1);
}
TEST_CASE(int10_00_goes_back_to_page_0) {
    fresh_ready();
    video(0x05, 2);
    video(0x00, 0x03);

    // Expected
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_PAGE), 0);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_VIDEO_PAGE_OFF), 0);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 0);           // not left at the start of page 2
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_MODE_REG), 0x29);
}
TEST_CASE(int10_0a_writes_the_character_only) {
    // Initial values
    fresh_ready();
    place_cursor(2, 4);
    poke_cell(2, 5, 0x1F41);                        // a cell with its own colours
    set8(REG_BH, 0);
    set8(REG_BL, 0x4E);                             // ignored in text mode
    set16(REG_ECX, 3);
    TEST_ASSERT(video(0x0A, 'B'));

    // Expected
    TEST_ASSERT_EQ_U32(cell(2, 3), BLANK);
    TEST_ASSERT_EQ_U32(cell(2, 4), 0x0742);
    TEST_ASSERT_EQ_U32(cell(2, 5), 0x1F42);         // attribute kept
    TEST_ASSERT_EQ_U32(cell(2, 6), 0x0742);
    TEST_ASSERT_EQ_U32(cell(2, 7), BLANK);
    TEST_ASSERT_EQ_U32(cursor(), 0x0204);           // the cursor does not move
}
TEST_CASE(int10_0a_writes_to_the_page_in_bh) {
    fresh_ready();
    bios_bda_write16(&m.bios, BDA_CURSOR_POS + 2, 0x0102);  // page 1 cursor at row 1, column 2
    set8(REG_BH, 1);
    set16(REG_ECX, 1);
    video(0x0A, 'Z');
    TEST_ASSERT_EQ_U32(page_cell(1, 1, 2) & 0xFF, 'Z');
    TEST_ASSERT_EQ_U32(cell(1, 2), BLANK);
}
TEST_CASE(int10_13_writes_with_the_attribute_in_bl) {
    fresh_ready();
    TEST_ASSERT(write_string(0x01, 0x1F, 5, 40, "AB", 2, 2));

    // Expected
    TEST_ASSERT_EQ_U32(cell(5, 40), 0x1F41);
    TEST_ASSERT_EQ_U32(cell(5, 41), 0x1F42);
    TEST_ASSERT_EQ_U32(cell(5, 42), BLANK);
    TEST_ASSERT_EQ_U32(cursor(), 0x052A);           // left after the string
    TEST_ASSERT_EQ_U32(crtc_cursor(), 5 * 80 + 42);
    TEST_ASSERT(at_caller());
}
TEST_CASE(int10_13_obeys_control_codes) {
    fresh_ready();
    write_string(0x01, 0x07, 5, 10, "A\r\nB", 4, 4);

    // Expected: CR and LF move, they are not drawn
    TEST_ASSERT_EQ_U32(cell(5, 10) & 0xFF, 'A');
    TEST_ASSERT_EQ_U32(cell(5, 11), BLANK);
    TEST_ASSERT_EQ_U32(cell(6, 0) & 0xFF, 'B');
    TEST_ASSERT_EQ_U32(cursor(), 0x0601);
}
TEST_CASE(int10_13_al_0_puts_the_cursor_back) {
    fresh_ready();
    place_cursor(9, 3);
    write_string(0x00, 0x07, 5, 10, "AB", 2, 2);

    // Expected: back where it was before the call, not at DH and DL
    TEST_ASSERT(screen_shows(5, 10, "AB"));
    TEST_ASSERT_EQ_U32(cursor(), 0x0903);
    TEST_ASSERT_EQ_U32(crtc_cursor(), 9 * 80 + 3);
}
TEST_CASE(int10_13_reads_attribute_pairs) {
    fresh_ready();
    write_string(0x03, 0x70, 0, 0, "A\x1F" "B\x2E", 4, 2);   // CX counts characters, not bytes

    // Expected: BL is not used
    TEST_ASSERT_EQ_U32(cell(0, 0), 0x1F41);
    TEST_ASSERT_EQ_U32(cell(0, 1), 0x2E42);
    TEST_ASSERT_EQ_U32(cell(0, 2), BLANK);
    TEST_ASSERT_EQ_U32(cursor(), 0x0002);
}
TEST_CASE(int10_13_scrolls_past_the_last_row) {
    fresh_ready();
    poke_cell(1, 0, 0x0758);                        // 'X' on row 1
    write_string(0x01, 0x07, 24, 79, "AB", 2, 2);

    // Expected: A filled the last cell, the screen moved up, B starts the new last row
    TEST_ASSERT_EQ_U32(cell(0, 0) & 0xFF, 'X');
    TEST_ASSERT_EQ_U32(cell(23, 79) & 0xFF, 'A');
    TEST_ASSERT_EQ_U32(cell(24, 0) & 0xFF, 'B');
    TEST_ASSERT_EQ_U32(cursor(), 0x1801);
}
TEST_CASE(int10_13_rejects_a_bad_mode_or_position) {
    // Initial values
    fresh_ready();
    fill_screen();
    place_cursor(9, 3);
    u8 bad[3][3] = {{0x04, 5, 10}, {0x01, 25, 0}, {0x01, 5, 80}};   // AL, row, column

    u32 count_wrong = 0;
    for(u8 i=0; i<3; i++) {
        write_string(bad[i][0], 0x1F, bad[i][1], bad[i][2], "AB", 2, 2);
        if(cursor() != 0x0903 || changed_outside(1, 1, 0, 0) != 0)
            count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int10_13_skips_a_page_that_is_not_shown) {
    fresh_ready();
    fill_screen();
    write_string(0x01, 0x1F, 5, 10, "AB", 2, 2);    // sets BH to 0, replaced below
    fill_screen();
    place_cursor(9, 3);
    set8(REG_BH, 1);
    set16(REG_ECX, 2);
    set8(REG_DH, 5);
    set8(REG_DL, 10);
    video(0x13, 0x01);

    // Expected: neither page is written, neither cursor moves
    TEST_ASSERT_EQ_U32(changed_outside(1, 1, 0, 0), 0);
    TEST_ASSERT_EQ_U32(page_cell(1, 5, 10), 0x0000);
    TEST_ASSERT_EQ_U32(cursor(), 0x0903);
    TEST_ASSERT_EQ_U32(page_cursor(1), 0x0000);
}
TEST_CASE(int10_1210_reports_a_colour_vga_with_256k) {
    fresh_ready();
    set16(REG_EBX, 0xFF10);
    set16(REG_ECX, 0xFFFF);
    TEST_ASSERT(video(0x12, 0x00));

    // Expected
    TEST_ASSERT_EQ_U32(get8(REG_BH), 0x00);         // colour
    TEST_ASSERT_EQ_U32(get8(REG_BL), 0x03);         // 256K, anything but 10h means EGA or better
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x0009);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x1200);
    TEST_ASSERT(at_caller());
}
TEST_CASE(int10_12_unknown_subfunction_changes_nothing) {
    fresh_ready();
    u8 subfunctions[4] = {0x00, 0x20, 0x30, 0x36};

    u32 count_wrong = 0;
    for(u8 i=0; i<4; i++) {
        set16(REG_EBX, 0x5500 | subfunctions[i]);
        set16(REG_ECX, 0x1234);
        video(0x12, 0x02);
        if(get16(REG_EAX) != 0x1202 || get16(REG_EBX) != (0x5500 | subfunctions[i]) || get16(REG_ECX) != 0x1234)
            count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int10_1a00_reports_a_colour_vga) {
    fresh_ready();
    set16(REG_EBX, 0xFFFF);
    TEST_ASSERT(video(0x1A, 0x00));

    // Expected
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x1A1A);     // AL = 1Ah says the function exists
    TEST_ASSERT_EQ_U32(get8(REG_BL), 0x08);         // active display
    TEST_ASSERT_EQ_U32(get8(REG_BH), 0x00);         // no second display
}
TEST_CASE(int10_1a01_is_accepted_and_stores_nothing) {
    fresh_ready();
    set16(REG_EBX, 0x0001);                         // ask for a monochrome display
    video(0x1A, 0x01);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0x1A);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x0001);

    video(0x1A, 0x00);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x0008);     // still the colour VGA
}
TEST_CASE(int10_1a_unknown_subfunction_changes_nothing) {
    fresh_ready();
    set16(REG_EBX, 0x1234);
    video(0x1A, 0x02);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x1A02);     // AL is not 1Ah
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x1234);
}
TEST_CASE(int10_1003_bl_0_gives_sixteen_backgrounds) {
    fresh_ready();
    set8(REG_BL, 0x00);
    TEST_ASSERT(video(0x10, 0x03));

    // Expected: only the blink bit changes, in the register and in its BDA copy
    TEST_ASSERT_EQ_U32(ac[0x10], 0x04);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_MODE_REG), 0x09);
    TEST_ASSERT_EQ_U32(nth_write(0x3C0, 0), 0x30);  // the index keeps the display on
    TEST_ASSERT_EQ_U32(writes_to(0x3C0), 2);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x1003);
}
TEST_CASE(int10_1003_bl_1_turns_blink_back_on) {
    fresh_ready();
    set8(REG_BL, 0x00);
    video(0x10, 0x03);
    set8(REG_BL, 0x01);
    video(0x10, 0x03);
    TEST_ASSERT_EQ_U32(ac[0x10], 0x0C);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_VIDEO_MODE_REG), 0x29);
}
TEST_CASE(int10_1003_works_with_the_flip_flop_on_data) {
    fresh_ready();
    ac_data = true;                                 // a guest left the port half way
    set8(REG_BL, 0x00);
    video(0x10, 0x03);
    TEST_ASSERT_EQ_U32(ac[0x10], 0x04);
    TEST_ASSERT_EQ_U32(ac[0x00], 0x00);             // the mode byte did not land in another register
}
TEST_CASE(int10_10_unknown_subfunction_changes_nothing) {
    fresh_ready();
    u8 subfunctions[4] = {0x00, 0x02, 0x13, 0x1B};

    u32 count_wrong = 0;
    for(u8 i=0; i<4; i++) {
        set16(REG_EBX, 0x1234);
        video(0x10, subfunctions[i]);
        if(get16(REG_EBX) != 0x1234 || get8(REG_AL) != subfunctions[i])
            count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(writes_to(0x3C0), 0);
    TEST_ASSERT_EQ_U32(ac[0x10], 0x0C);
}
/* level of a colour table at 5000h 0100h, a different value for every byte */
static u8 colour_level(u32 i) {
    return (u8) ((i * 7 + 3) & 0x3F);
}
/* ES:DX on a table of count colours at 5000h 0100h, BX and CX as the block functions take them */
static void colour_block(u16 first, u16 count, bool filled) {
    segment_load_real_mode(&m.cpu, SEG_ES, 0x5000);
    for(u32 i=0; i<(u32) count * 3 && i<768; i++)
        mem_write8(&m.mem, 0x50100 + i, filled ? colour_level(i) : 0xEE);
    set16(REG_EBX, first);
    set16(REG_ECX, count);
    set16(REG_EDX, 0x0100);
}
TEST_CASE(int10_1010_sets_one_colour) {
    // Initial values
    fresh_ready();
    set16(REG_EBX, 0x0021);
    set8(REG_DH, 0x3F);
    set8(REG_CH, 0x15);
    set8(REG_CL, 0x2A);
    TEST_ASSERT(video(0x10, 0x10));

    // Expected: red, green, blue in that order, and no other register
    TEST_ASSERT_EQ_U32(dac[0x21][0], 0x3F);
    TEST_ASSERT_EQ_U32(dac[0x21][1], 0x15);
    TEST_ASSERT_EQ_U32(dac[0x21][2], 0x2A);
    TEST_ASSERT_EQ_U32(dac[0x20][2], 0x00);
    TEST_ASSERT_EQ_U32(dac[0x22][0], 0x00);
    TEST_ASSERT_EQ_U32(writes_to(0x3C8), 1);
    TEST_ASSERT_EQ_U32(writes_to(0x3C9), 3);
}
TEST_CASE(int10_1010_keeps_the_registers) {
    fresh_ready();
    set16(REG_EBX, 0x0005);
    set16(REG_ECX, 0x1122);
    set16(REG_EDX, 0x3344);
    video(0x10, 0x10);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x1010);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x0005);
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x1122);
    TEST_ASSERT_EQ_U32(get16(REG_EDX), 0x3344);
}
TEST_CASE(int10_1012_sets_a_block_of_colours) {
    // Initial values
    fresh_ready();
    colour_block(0x10, 32, true);
    TEST_ASSERT(video(0x10, 0x12));

    // Expected
    u32 count_wrong = 0;
    for(u32 i=0; i<32 * 3; i++)
        if(dac[0x10 + i / 3][i % 3] != colour_level(i))
            count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(dac[0x0F][2], 0x00);         // the register before the block
    TEST_ASSERT_EQ_U32(dac[0x30][0], 0x00);         // and the one after it
    TEST_ASSERT_EQ_U32(nth_write(0x3C8, 0), 0x10);
    TEST_ASSERT_EQ_U32(writes_to(0x3C8), 1);        // the register number goes up by itself
    TEST_ASSERT_EQ_U32(writes_to(0x3C9), 96);
}
TEST_CASE(int10_1012_sets_all_256_colours) {
    fresh_ready();
    colour_block(0, 256, true);
    video(0x10, 0x12);
    u32 count_wrong = 0;
    for(u32 i=0; i<768; i++)
        if(dac[i / 3][i % 3] != colour_level(i))
            count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int10_1012_with_no_colours_writes_nothing) {
    fresh_ready();
    colour_block(0x10, 0, true);
    video(0x10, 0x12);
    TEST_ASSERT_EQ_U32(writes_to(0x3C9), 0);
}
TEST_CASE(int10_1012_stops_at_the_last_register) {
    fresh_ready();
    colour_block(0xFE, 8, true);                    // only two registers are left
    video(0x10, 0x12);
    TEST_ASSERT_EQ_U32(writes_to(0x3C9), 6);
    TEST_ASSERT_EQ_U32(dac[0xFF][2], colour_level(5));
    TEST_ASSERT_EQ_U32(dac[0x00][0], 0x00);         // did not wrap to the first register
}
TEST_CASE(int10_1012_keeps_the_registers) {
    fresh_ready();
    colour_block(0x10, 4, true);
    video(0x10, 0x12);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x1012);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x0010);
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 4);
    TEST_ASSERT_EQ_U32(get16(REG_EDX), 0x0100);
}
TEST_CASE(int10_1015_reads_one_colour) {
    // Initial values
    fresh_ready();
    dac[0x42][0] = 0x11;
    dac[0x42][1] = 0x22;
    dac[0x42][2] = 0x33;
    set16(REG_EBX, 0x0042);
    set16(REG_ECX, 0xFFFF);
    set16(REG_EDX, 0xFFAA);
    TEST_ASSERT(video(0x10, 0x15));

    // Expected: DL is not part of the answer
    TEST_ASSERT_EQ_U32(get8(REG_DH), 0x11);
    TEST_ASSERT_EQ_U32(get8(REG_CH), 0x22);
    TEST_ASSERT_EQ_U32(get8(REG_CL), 0x33);
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0xAA);
    TEST_ASSERT_EQ_U32(nth_write(0x3C7, 0), 0x42);
    TEST_ASSERT_EQ_U32(writes_to(0x3C9), 0);
}
TEST_CASE(int10_1015_reads_back_what_1010_set) {
    fresh_ready();
    set16(REG_EBX, 0x0007);
    set8(REG_DH, 0x01);
    set8(REG_CH, 0x02);
    set8(REG_CL, 0x03);
    video(0x10, 0x10);
    set16(REG_ECX, 0x0000);
    set16(REG_EDX, 0x0000);
    video(0x10, 0x15);
    TEST_ASSERT_EQ_U32(get8(REG_DH), 0x01);
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x0203);
}
TEST_CASE(int10_1017_reads_a_block_of_colours) {
    // Initial values
    fresh_ready();
    for(u32 i=0; i<768; i++)
        dac[i / 3][i % 3] = colour_level(i);
    colour_block(0x20, 16, false);
    TEST_ASSERT(video(0x10, 0x17));

    // Expected
    u32 count_wrong = 0;
    for(u32 i=0; i<16 * 3; i++)
        if(mem_read8(&m.mem, 0x50100 + i) != colour_level(0x20 * 3 + i))
            count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x50100 + 48), 0x00);  // nothing past the block
    TEST_ASSERT_EQ_U32(nth_write(0x3C7, 0), 0x20);
    TEST_ASSERT_EQ_U32(writes_to(0x3C9), 0);
}
TEST_CASE(int10_1017_stops_at_the_last_register) {
    fresh_ready();
    dac[0xFF][2] = 0x2B;
    dac[0x00][0] = 0x19;
    colour_block(0xFF, 4, false);                   // only one register is left
    video(0x10, 0x17);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x50102), 0x2B);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x50103), 0xEE);   // untouched
}
TEST_CASE(int10_1017_reads_back_what_1012_set) {
    fresh_ready();
    colour_block(0x40, 8, true);
    video(0x10, 0x12);
    segment_load_real_mode(&m.cpu, SEG_ES, 0x6000);
    video(0x10, 0x17);
    u32 count_wrong = 0;
    for(u32 i=0; i<8 * 3; i++)
        if(mem_read8(&m.mem, 0x60100 + i) != colour_level(i))
            count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}

/* ---------------------------------------------------------------- keyboard */

TEST_CASE(kbd_buffer_holds_15_keys_in_order) {
    fresh_ready();
    u16 key = 0xFFFF;
    TEST_ASSERT(!bios_kbd_buffer_pop(&m.bios, &key, false));            // empty
    TEST_ASSERT_EQ_U32(key, 0xFFFF);
    for(u16 i = 0; i < 15; i++)
        TEST_ASSERT(bios_kbd_buffer_push(&m.bios, 0x1000 + i));
    TEST_ASSERT(!bios_kbd_buffer_push(&m.bios, 0x2222));                // the 16th slot is never used
    for(u16 i = 0; i < 15; i++) {
        TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
        TEST_ASSERT_EQ_U32(key, 0x1000 + i);
    }
    TEST_ASSERT(!bios_kbd_buffer_pop(&m.bios, &key, false));

    // many round trips: the pointers wrap and stay inside 1Eh-3Dh
    for(u16 i = 0; i < 100; i++) {
        TEST_ASSERT(bios_kbd_buffer_push(&m.bios, 0x3000 + i));
        TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
        TEST_ASSERT_EQ_U32(key, 0x3000 + i);
        u16 head = bios_bda_read16(&m.bios, BDA_KBD_BUF_HEAD);
        TEST_ASSERT(head >= BDA_KBD_BUFFER && head < BDA_KBD_BUFFER + 32 && (head & 1) == 0);
    }
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_RECAL), 0);   // the byte after the buffer is intact
}
TEST_CASE(kbd_buffer_peek_leaves_the_key) {
    fresh_ready();
    u16 key = 0;
    bios_kbd_buffer_push(&m.bios, 0x1E61);
    bios_kbd_buffer_push(&m.bios, 0x3062);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, true));
    TEST_ASSERT_EQ_U32(key, 0x1E61);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, true));
    TEST_ASSERT_EQ_U32(key, 0x1E61);                // still the first one
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x1E61);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x3062);
}
TEST_CASE(irq1_queues_scan_code_and_ascii) {
    fresh_ready();
    u16 key = 0;
    set32(REG_EAX, 0xCAFE1234);                     // the interrupted program's register
    scan(0x1E);                                     // 'a' pressed
    TEST_ASSERT(call(BIOS_INT_KBD_IRQ1));
    TEST_ASSERT_EQ_U32(eoi_count(), 1);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x1E61);
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0xCAFE1234);
    TEST_ASSERT(at_caller());

    scan(0x9E);                                     // 'a' released: acknowledged, nothing queued
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT_EQ_U32(eoi_count(), 2);
    TEST_ASSERT(!bios_kbd_buffer_pop(&m.bios, &key, false));

    scan(0x1C);                                     // Enter
    scan(0x39);                                     // space
    scan(0x3B);                                     // F1: no ASCII
    call(BIOS_INT_KBD_IRQ1);
    call(BIOS_INT_KBD_IRQ1);
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x1C0D);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x3920);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x3B00);
}
TEST_CASE(irq1_tracks_shift_ctrl_and_caps_lock) {
    fresh_ready();
    u16 key = 0;
    scan(0x2A);                                     // left Shift down
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_KBD_FLAGS1), 0x02);
    TEST_ASSERT(!bios_kbd_buffer_pop(&m.bios, &key, true));             // modifiers are never queued
    scan(0x1E);                                     // 'A'
    scan(0x02);                                     // '!'
    call(BIOS_INT_KBD_IRQ1);
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x1E41);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x0221);
    scan(0xAA);                                     // left Shift up
    scan(0x36);                                     // right Shift down
    call(BIOS_INT_KBD_IRQ1);
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_KBD_FLAGS1), 0x01);
    scan(0xB6);                                     // right Shift up
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_KBD_FLAGS1), 0x00);

    scan(0x1D);                                     // Ctrl down
    scan(0x2E);                                     // Ctrl+C
    scan(0x9D);                                     // Ctrl up
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_KBD_FLAGS1), 0x04);
    call(BIOS_INT_KBD_IRQ1);
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x2E03);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_KBD_FLAGS1), 0x00);

    scan(0x3A);                                     // Caps Lock press + release: toggles once
    scan(0xBA);
    call(BIOS_INT_KBD_IRQ1);
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_KBD_FLAGS1), 0x40);
    scan(0x1E);                                     // letters are upper case
    scan(0x02);                                     // digits are not shifted
    call(BIOS_INT_KBD_IRQ1);
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x1E41);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x0231);
    scan(0x2A);                                     // Shift with Caps Lock: lower case again
    scan(0x1E);
    call(BIOS_INT_KBD_IRQ1);
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x1E61);
    TEST_ASSERT_EQ_U32(eoi_count(), 15);            // one acknowledge per interrupt, whatever the key
}
TEST_CASE(irq1_extended_prefix_covers_one_code) {
    fresh_ready();
    u16 key = 0;
    scan(0xE0);                                     // prefix: nothing queued yet
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT(!bios_kbd_buffer_pop(&m.bios, &key, true));
    TEST_ASSERT_EQ_U32(eoi_count(), 1);
    scan(0x48);                                     // up arrow
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x48E0);                // grey keys carry E0h in the low byte
    scan(0xE0);                                     // grey '/': extended, so not the '/' of the main block
    scan(0x35);
    call(BIOS_INT_KBD_IRQ1);
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0xE02F);
    scan(0x35);                                     // the prefix is gone: plain '/'
    call(BIOS_INT_KBD_IRQ1);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x352F);
}
TEST_CASE(int16_00_returns_the_oldest_key) {
    fresh_ready();
    bios_kbd_buffer_push(&m.bios, 0x1E61);
    bios_kbd_buffer_push(&m.bios, 0x3062);
    set32(REG_EAX, 0xAAAA0000);
    TEST_ASSERT(call(BIOS_INT_KEYBOARD));
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0xAAAA1E61); // AH = scan code, AL = ASCII, upper half untouched
    TEST_ASSERT(at_caller());
    set8(REG_AH, 0x10);                             // enhanced read: same buffer
    call(BIOS_INT_KEYBOARD);
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x3062);
    u16 key;
    TEST_ASSERT(!bios_kbd_buffer_pop(&m.bios, &key, true));
}
TEST_CASE(int16_00_waits_on_its_stub_for_irq1) {
    fresh_ready();
    set_flag(EFLAGS_IF, true);
    set8(REG_AH, 0x00);
    TEST_ASSERT(call(BIOS_INT_KEYBOARD));           // buffer empty
    TEST_ASSERT_EQ_U32(pc(), m.bios.entry_points[BIOS_INT_KEYBOARD]);   // parked on the stub: it traps again
    TEST_ASSERT_EQ_U32(get16(REG_ESP), CALLER_SP - 6);                  // the caller's frame is still there
    TEST_ASSERT(flag(EFLAGS_IF));                   // interrupts are open so IRQ1 can arrive

    // trapping again without a key changes nothing
    bios_trap(&m.bios, pc());
    TEST_ASSERT_EQ_U32(pc(), m.bios.entry_points[BIOS_INT_KEYBOARD]);
    TEST_ASSERT_EQ_U32(get16(REG_ESP), CALLER_SP - 6);

    // IRQ1 interrupts the wait, queues the key and returns to the same stub
    scan(0x23);                                     // 'h'
    TEST_ASSERT(call(BIOS_INT_KBD_IRQ1));
    TEST_ASSERT_EQ_U32(pc(), m.bios.entry_points[BIOS_INT_KEYBOARD]);
    TEST_ASSERT_EQ_U32(get16(REG_ESP), CALLER_SP - 6);

    // this time the service completes
    bios_trap(&m.bios, pc());
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x2368);
    TEST_ASSERT(at_caller());
    TEST_ASSERT(flag(EFLAGS_IF));
}
TEST_CASE(int16_01_reports_through_zf) {
    fresh_ready();
    set16(REG_EAX, 0x0100);
    set_flag(EFLAGS_ZF, false);
    TEST_ASSERT(call(BIOS_INT_KEYBOARD));
    TEST_ASSERT(flag(EFLAGS_ZF));                   // ZF = 1: no key
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x0100);     // AX unchanged
    TEST_ASSERT(at_caller());

    bios_kbd_buffer_push(&m.bios, 0x1E61);
    set16(REG_EAX, 0x0100);
    call(BIOS_INT_KEYBOARD);
    TEST_ASSERT(!flag(EFLAGS_ZF));                  // ZF = 0: key in AX
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x1E61);
    set16(REG_EAX, 0x1100);                         // and it is still there
    call(BIOS_INT_KEYBOARD);
    TEST_ASSERT(!flag(EFLAGS_ZF));
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x1E61);
}
TEST_CASE(int16_02_returns_the_shift_flags) {
    fresh_ready();
    scan(0x2A);                                     // left Shift
    scan(0x1D);                                     // Ctrl
    call(BIOS_INT_KBD_IRQ1);
    call(BIOS_INT_KBD_IRQ1);
    set16(REG_EAX, 0x0200);
    TEST_ASSERT(call(BIOS_INT_KEYBOARD));
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0x06);
    TEST_ASSERT(at_caller());
}

/* send one scan code through IRQ1 */
static void press(u8 code) {
    scan(code);
    call(BIOS_INT_KBD_IRQ1);
}
/* send one scan code behind the E0 prefix */
static void press_grey(u8 code) {
    press(0xE0);
    press(code);
}
/* oldest key word in the buffer, 0 when it is empty */
static u16 next_key(void) {
    u16 key = 0;
    bios_kbd_buffer_pop(&m.bios, &key, false);
    return key;
}
/* one of the three keyboard flag bytes */
static u8 kbd_flags(u16 offset) {
    return bios_bda_read8(&m.bios, offset);
}
/* INT 16h read with the function in AH, returns AX */
static u16 read_key(u8 ah) {
    set8(REG_AH, ah);
    call(BIOS_INT_KEYBOARD);
    return get16(REG_EAX);
}
TEST_CASE(post_reports_an_enhanced_keyboard) {
    fresh_ready();
    // Expected
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x00);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x00);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS3), 0x10);    // bit 4 says the 101 key functions work
}
TEST_CASE(irq1_alt_picks_the_alt_column) {
    fresh_ready();
    press(0x38);                                    // Alt down
    press(0x1E);                                    // A
    press(0x02);                                    // 1
    press(0x3B);                                    // F1
    press(0x1C);                                    // Enter
    // Expected
    TEST_ASSERT_EQ_U32(next_key(), 0x1E00);
    TEST_ASSERT_EQ_U32(next_key(), 0x7800);         // the scan code half changes too
    TEST_ASSERT_EQ_U32(next_key(), 0x6800);
    TEST_ASSERT_EQ_U32(next_key(), 0x1CF0);         // stored with the F0h marker
    press(0xB8);                                    // Alt up
    press(0x1E);
    TEST_ASSERT_EQ_U32(next_key(), 0x1E61);
}
TEST_CASE(irq1_ctrl_picks_the_ctrl_column) {
    fresh_ready();
    press(0x1D);                                    // Ctrl down
    press(0x1C);                                    // Enter
    press(0x3B);                                    // F1
    press(0x0E);                                    // Backspace
    press(0x07);                                    // 6
    // Expected
    TEST_ASSERT_EQ_U32(next_key(), 0x1C0A);
    TEST_ASSERT_EQ_U32(next_key(), 0x5E00);
    TEST_ASSERT_EQ_U32(next_key(), 0x0E7F);
    TEST_ASSERT_EQ_U32(next_key(), 0x071E);
    press(0x02);                                    // Ctrl with 1 is no key at all
    TEST_ASSERT_EQ_U32(next_key(), 0);
    TEST_ASSERT_EQ_U32(eoi_count(), 6);             // still acknowledged
}
TEST_CASE(irq1_alt_wins_over_ctrl_and_ctrl_over_shift) {
    fresh_ready();
    press(0x2A);                                    // Shift down
    press(0x1D);                                    // Ctrl down
    press(0x1E);
    TEST_ASSERT_EQ_U32(next_key(), 0x1E01);         // Ctrl column, Shift ignored
    press(0x38);                                    // Alt down
    press(0x1E);
    TEST_ASSERT_EQ_U32(next_key(), 0x1E00);         // Alt column
}
TEST_CASE(irq1_shift_reaches_the_function_keys) {
    fresh_ready();
    press(0x3B);                                    // F1
    press(0x57);                                    // F11
    press(0x58);                                    // F12
    TEST_ASSERT_EQ_U32(next_key(), 0x3B00);
    TEST_ASSERT_EQ_U32(next_key(), 0x8500);
    TEST_ASSERT_EQ_U32(next_key(), 0x8600);
    press(0x36);                                    // right Shift down
    press(0x3B);
    press(0x57);
    press(0x0F);                                    // Tab
    // Expected
    TEST_ASSERT_EQ_U32(next_key(), 0x5400);
    TEST_ASSERT_EQ_U32(next_key(), 0x8700);
    TEST_ASSERT_EQ_U32(next_key(), 0x0F00);         // back tab has no ASCII
}
TEST_CASE(irq1_num_lock_inverts_shift_on_the_keypad) {
    fresh_ready();
    press(0x47);                                    // keypad 7, Num Lock off
    TEST_ASSERT_EQ_U32(next_key(), 0x4700);         // Home
    press(0x2A);
    press(0x47);
    press(0xAA);
    TEST_ASSERT_EQ_U32(next_key(), 0x4737);         // Shift gives the digit

    press(0x45);                                    // Num Lock on
    press(0xC5);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x20);
    press(0x47);
    press(0x53);                                    // keypad period
    TEST_ASSERT_EQ_U32(next_key(), 0x4737);
    TEST_ASSERT_EQ_U32(next_key(), 0x532E);
    press(0x2A);
    press(0x47);
    press(0x02);                                    // the top row does not follow Num Lock
    TEST_ASSERT_EQ_U32(next_key(), 0x4700);         // Shift takes it back to Home
    TEST_ASSERT_EQ_U32(next_key(), 0x0221);
}
TEST_CASE(irq1_grey_keys_queue_e0) {
    fresh_ready();
    press_grey(0x48);                               // grey Up
    press_grey(0x47);                               // grey Home
    press_grey(0x53);                               // grey Delete
    press_grey(0x1C);                               // keypad Enter
    press_grey(0x35);                               // keypad slash
    // Expected
    TEST_ASSERT_EQ_U32(next_key(), 0x48E0);
    TEST_ASSERT_EQ_U32(next_key(), 0x47E0);
    TEST_ASSERT_EQ_U32(next_key(), 0x53E0);
    TEST_ASSERT_EQ_U32(next_key(), 0xE00D);
    TEST_ASSERT_EQ_U32(next_key(), 0xE02F);

    press(0x45);                                    // Num Lock makes no difference to them
    press_grey(0x48);
    TEST_ASSERT_EQ_U32(next_key(), 0x48E0);
    press(0x2A);                                    // nor does Shift
    press_grey(0x48);
    TEST_ASSERT_EQ_U32(next_key(), 0x48E0);
}
TEST_CASE(irq1_grey_keys_follow_ctrl_and_alt) {
    fresh_ready();
    press(0x1D);                                    // Ctrl down
    press_grey(0x48);
    press_grey(0x1C);
    press_grey(0x35);
    press(0x9D);
    TEST_ASSERT_EQ_U32(next_key(), 0x8DE0);
    TEST_ASSERT_EQ_U32(next_key(), 0xE00A);
    TEST_ASSERT_EQ_U32(next_key(), 0x9500);

    press(0x38);                                    // Alt down
    press_grey(0x48);
    press_grey(0x53);
    press_grey(0x1C);
    TEST_ASSERT_EQ_U32(next_key(), 0x9800);         // scan code plus 50h
    TEST_ASSERT_EQ_U32(next_key(), 0xA300);
    TEST_ASSERT_EQ_U32(next_key(), 0xA600);
    press(0x48);                                    // Alt with a keypad digit queues nothing
    TEST_ASSERT_EQ_U32(next_key(), 0);
}
TEST_CASE(irq1_ignores_fake_shifts) {
    fresh_ready();
    press_grey(0x2A);                               // fake left Shift down
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x00);
    press_grey(0x48);
    press_grey(0xC8);
    press_grey(0xAA);                               // fake left Shift up
    TEST_ASSERT_EQ_U32(next_key(), 0x48E0);
    TEST_ASSERT_EQ_U32(next_key(), 0);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x00);

    press(0x2A);                                    // a real Shift survives the fake release
    press_grey(0xAA);
    press_grey(0xB6);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x02);
    press_grey(0x36);                               // the prefix is used up by the fake one
    press(0x1E);
    TEST_ASSERT_EQ_U32(next_key(), 0x1E41);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS3) & 0x02, 0);
}
TEST_CASE(irq1_tracks_left_and_right_ctrl) {
    fresh_ready();
    press(0x1D);                                    // left Ctrl down
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x04);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x01);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS3) & 0x0C, 0x00);
    press_grey(0x1D);                               // right Ctrl down
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS3) & 0x0C, 0x04);
    press(0x9D);                                    // left Ctrl up, the right one is still held
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x04);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x00);
    press(0x2E);
    TEST_ASSERT_EQ_U32(next_key(), 0x2E03);
    press_grey(0x9D);                               // right Ctrl up
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x00);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS3) & 0x0C, 0x00);
    TEST_ASSERT_EQ_U32(next_key(), 0);              // modifiers are never queued
}
TEST_CASE(irq1_tracks_left_and_right_alt) {
    fresh_ready();
    press_grey(0x38);                               // right Alt down
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x08);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x00);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS3) & 0x0C, 0x08);
    press(0x38);                                    // left Alt down
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x02);
    press_grey(0xB8);                               // right Alt up, the left one is still held
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x08);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS3) & 0x0C, 0x00);
    press(0xB8);                                    // left Alt up
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x00);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x00);
}
TEST_CASE(irq1_lock_keys_toggle_and_report_held) {
    fresh_ready();
    press(0x3A);                                    // Caps Lock down
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x40);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x40);
    press(0xBA);                                    // up, the state stays and the held bit goes
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x40);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x00);
    press(0x46);                                    // Scroll Lock down
    press(0x45);                                    // Num Lock down
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x70);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x30);
    press(0xC6);
    press(0xC5);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x00);

    press(0x3A);                                    // a held key repeats its press
    press(0x3A);                                    // and each repeat flips the state again
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x70);
    TEST_ASSERT_EQ_U32(next_key(), 0);              // lock keys are never queued
}
TEST_CASE(irq1_insert_is_queued_without_a_state) {
    fresh_ready();
    press(0x52);                                    // keypad 0 Ins
    press_grey(0x52);                               // grey Insert
    // Expected
    TEST_ASSERT_EQ_U32(next_key(), 0x5200);
    TEST_ASSERT_EQ_U32(next_key(), 0x52E0);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x00);
}
TEST_CASE(irq1_pause_does_not_toggle_num_lock) {
    fresh_ready();
    u8 pause[6] = {0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5};
    for(u8 i=0; i<6; i++)
        press(pause[i]);
    // Expected
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x00);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x00);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS3), 0x10);    // no prefix left behind
    TEST_ASSERT_EQ_U32(next_key(), 0);
    TEST_ASSERT_EQ_U32(eoi_count(), 6);
    press(0x45);                                    // the real Num Lock still works
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x20);
}
TEST_CASE(irq1_drops_print_screen) {
    fresh_ready();
    press_grey(0x2A);                               // Print Screen down
    press_grey(0x37);
    press_grey(0xB7);                               // and up
    press_grey(0xAA);
    // Expected
    TEST_ASSERT_EQ_U32(next_key(), 0);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x00);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x00);
    press(0x37);                                    // the keypad star is still a key
    TEST_ASSERT_EQ_U32(next_key(), 0x372A);
}
TEST_CASE(irq1_ignores_codes_past_the_table) {
    fresh_ready();
    press(0x59);
    press(0x7F);
    press_grey(0x5B);                               // a key newer than the table
    // Expected
    TEST_ASSERT_EQ_U32(next_key(), 0);
    TEST_ASSERT_EQ_U32(eoi_count(), 4);
    press(0x58);                                    // F12 is the last row
    TEST_ASSERT_EQ_U32(next_key(), 0x8600);
}
TEST_CASE(int16_00_hides_the_grey_keys) {
    fresh_ready();
    u16 stored[7] = {0x48E0, 0xE00D, 0xE00A, 0xE02F, 0x1CF0, 0x00E0, 0x1E61};
    u16 seen[7]   = {0x4800, 0x1C0D, 0x1C0A, 0x352F, 0x1C00, 0x00E0, 0x1E61};
    for(u8 i=0; i<7; i++)
        bios_kbd_buffer_push(&m.bios, stored[i]);
    // Expected
    int count_wrong = 0;
    for(u8 i=0; i<7; i++)
        if(read_key(0x00) != seen[i]) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);             // 00E0h is a typed character and stays
    TEST_ASSERT(at_caller());
}
TEST_CASE(int16_10_returns_them_raw) {
    fresh_ready();
    u16 stored[6] = {0x48E0, 0xE00D, 0xE00A, 0xE02F, 0x1CF0, 0x00F0};
    u16 seen[6]   = {0x48E0, 0xE00D, 0xE00A, 0xE02F, 0x1C00, 0x00F0};
    for(u8 i=0; i<6; i++)
        bios_kbd_buffer_push(&m.bios, stored[i]);
    // Expected
    int count_wrong = 0;
    for(u8 i=0; i<6; i++)
        if(read_key(0x10) != seen[i]) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);             // only the F0h marker is cleared
}
TEST_CASE(int16_01_and_11_peek_the_same_way) {
    fresh_ready();
    bios_kbd_buffer_push(&m.bios, 0x48E0);
    set_flag(EFLAGS_ZF, true);
    TEST_ASSERT_EQ_U32(read_key(0x01), 0x4800);
    TEST_ASSERT(!flag(EFLAGS_ZF));
    TEST_ASSERT_EQ_U32(read_key(0x11), 0x48E0);
    TEST_ASSERT(!flag(EFLAGS_ZF));
    TEST_ASSERT_EQ_U32(next_key(), 0x48E0);         // the buffer keeps the stored word
}
TEST_CASE(int16_05_stores_a_key) {
    fresh_ready();
    // Initial values
    set16(REG_ECX, 0x1E61);
    set8(REG_AL, 0xFF);
    set8(REG_AH, 0x05);
    TEST_ASSERT(call(BIOS_INT_KEYBOARD));
    // Expected
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0x00);
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x1E61);
    TEST_ASSERT_EQ_U32(read_key(0x00), 0x1E61);     // it comes back like a typed key
    TEST_ASSERT(at_caller());
}
TEST_CASE(int16_05_reports_a_full_buffer) {
    fresh_ready();
    int count_wrong = 0;
    for(u8 i=0; i<15; i++) {
        set16(REG_ECX, 0x1000 + i);
        set8(REG_AH, 0x05);
        call(BIOS_INT_KEYBOARD);
        if(get8(REG_AL) != 0x00) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    set16(REG_ECX, 0x2222);                         // one more than it holds
    set8(REG_AH, 0x05);
    call(BIOS_INT_KEYBOARD);
    // Expected
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0x01);
    TEST_ASSERT_EQ_U32(next_key(), 0x1000);         // the oldest key was not overwritten
}
TEST_CASE(int16_12_returns_both_flag_bytes) {
    fresh_ready();
    press_grey(0x1D);                               // right Ctrl
    press(0x38);                                    // left Alt
    press(0x3A);                                    // Caps Lock held
    set8(REG_AH, 0x12);
    TEST_ASSERT(call(BIOS_INT_KEYBOARD));
    // Expected
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0x4C);         // Ctrl, Alt, Caps Lock active
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x46);         // left Alt, right Ctrl, Caps Lock held
    TEST_ASSERT(at_caller());

    press(0xBA);                                    // Caps Lock up
    press(0x1D);                                    // left Ctrl joins
    set8(REG_AH, 0x12);
    call(BIOS_INT_KEYBOARD);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0x4C);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x07);         // prefix bits of 96h never leak in
}

/* ---------------------------------------------------------------- time */

TEST_CASE(irq0_counts_ticks_and_acknowledges) {
    fresh_ready();
    set32(REG_EAX, 0x12345678);
    set_flag(EFLAGS_CF, true);
    TEST_ASSERT(call(BIOS_INT_TIMER_IRQ0));
    TEST_ASSERT_EQ_U32(ticks(), 1);
    TEST_ASSERT_EQ_U32(eoi_count(), 1);
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0x12345678); // the interrupted program sees nothing
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT(at_caller());
    for(int i = 0; i < 9; i++)
        call(BIOS_INT_TIMER_IRQ0);
    TEST_ASSERT_EQ_U32(ticks(), 10);
    TEST_ASSERT_EQ_U32(eoi_count(), 10);
    // the low word carries into the high word
    bios_bda_write32(&m.bios, BDA_TIMER_TICKS, 0x0000FFFF);
    call(BIOS_INT_TIMER_IRQ0);
    TEST_ASSERT_EQ_U32(ticks(), 0x00010000);
    TEST_ASSERT_EQ_U32(writes_to(0x3F2), 0);        // an idle timeout never touches the floppy controller
}
TEST_CASE(irq0_wraps_at_midnight) {
    fresh_ready();
    bios_bda_write32(&m.bios, BDA_TIMER_TICKS, BIOS_TICKS_PER_DAY - 2);
    call(BIOS_INT_TIMER_IRQ0);
    TEST_ASSERT_EQ_U32(ticks(), BIOS_TICKS_PER_DAY - 1);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_TIMER_OVERFLOW), 0);
    call(BIOS_INT_TIMER_IRQ0);
    TEST_ASSERT_EQ_U32(ticks(), 0);
    TEST_ASSERT(bios_bda_read8(&m.bios, BDA_TIMER_OVERFLOW) != 0);
}
TEST_CASE(irq0_runs_the_floppy_motor_timeout) {
    fresh_ready();
    bios_bda_write8(&m.bios, BDA_FLOPPY_TIMEOUT, 2);
    bios_bda_write8(&m.bios, BDA_FLOPPY_MOTOR, 0x21);                   // motor 0 on, upper bits in use
    call(BIOS_INT_TIMER_IRQ0);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_TIMEOUT), 1);
    TEST_ASSERT_EQ_U32(writes_to(0x3F2), 0);        // still running
    call(BIOS_INT_TIMER_IRQ0);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_TIMEOUT), 0);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_MOTOR), 0x20);
    TEST_ASSERT_EQ_U32(writes_to(0x3F2), 1);
    TEST_ASSERT_EQ_U32(nth_write(0x3F2, 0), 0x0C);  // DOR: motors off, controller enabled
    call(BIOS_INT_TIMER_IRQ0);                      // expired: nothing more happens
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_TIMEOUT), 0);
    TEST_ASSERT_EQ_U32(writes_to(0x3F2), 1);
}
TEST_CASE(int1a_00_reads_ticks_and_clears_midnight) {
    fresh_ready();
    bios_bda_write32(&m.bios, BDA_TIMER_TICKS, 0x00123456);
    bios_bda_write8(&m.bios, BDA_TIMER_OVERFLOW, 1);
    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x0000);
    TEST_ASSERT(call(BIOS_INT_TIME));
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x0012);     // CX:DX = ticks
    TEST_ASSERT_EQ_U32(get16(REG_EDX), 0x3456);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);            // midnight passed since the last call
    TEST_ASSERT(!flag(EFLAGS_CF));
    set16(REG_EAX, 0x00FF);
    call(BIOS_INT_TIME);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0);            // reported once
    TEST_ASSERT_EQ_U32(ticks(), 0x00123456);        // reading does not change the count
    TEST_ASSERT(at_caller());
}
TEST_CASE(int1a_01_sets_the_tick_count) {
    fresh_ready();
    bios_bda_write8(&m.bios, BDA_TIMER_OVERFLOW, 1);
    set16(REG_EAX, 0x0100);
    set16(REG_ECX, 0x000A);
    set16(REG_EDX, 0xBCDE);
    TEST_ASSERT(call(BIOS_INT_TIME));
    TEST_ASSERT_EQ_U32(ticks(), 0x000ABCDE);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_TIMER_OVERFLOW), 0);
}
TEST_CASE(int1a_02_reads_the_rtc) {
    fresh_ready();
    rtc[0x04] = 0x23;                               // hours, BCD
    rtc[0x02] = 0x59;                               // minutes
    rtc[0x00] = 0x07;                               // seconds
    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x0200);
    TEST_ASSERT(call(BIOS_INT_TIME));
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_CH), 0x23);
    TEST_ASSERT_EQ_U32(get8(REG_CL), 0x59);
    TEST_ASSERT_EQ_U32(get8(REG_DH), 0x07);
    // an unknown function reports CF
    set16(REG_EAX, 0x7700);
    call(BIOS_INT_TIME);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT(at_caller());
}
TEST_CASE(int1a_04_reads_the_date) {
    fresh_ready();
    rtc[0x32] = 0x20;                               // century, BCD
    rtc[0x09] = 0x26;                               // year
    rtc[0x08] = 0x12;                               // month
    rtc[0x07] = 0x30;                               // day
    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x0400);
    TEST_ASSERT(call(BIOS_INT_TIME));
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_CH), 0x20);
    TEST_ASSERT_EQ_U32(get8(REG_CL), 0x26);
    TEST_ASSERT_EQ_U32(get8(REG_DH), 0x12);
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x30);
    TEST_ASSERT_EQ_U32(writes_to(0x71), 0);         // a read changes nothing in the chip
    TEST_ASSERT(at_caller());
}
TEST_CASE(int1a_02_04_ignore_update_in_progress) {
    fresh_ready();
    rtc[0x0A] = 0x80;                               // status A: update in progress
    rtc[0x04] = 0x23;
    rtc[0x07] = 0x30;

    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x0200);
    call(BIOS_INT_TIME);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_CH), 0x23);

    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x0400);
    call(BIOS_INT_TIME);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x30);
}
TEST_CASE(int1a_03_sets_the_time) {
    fresh_ready();
    rtc[0x0B] = 0x02;                               // status B: 24-hour, BCD

    // Initial values: 23:59:07, daylight saving on
    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x0300);
    set16(REG_ECX, 0x2359);                         // CH = hours, CL = minutes
    set16(REG_EDX, 0x0701);                         // DH = seconds, DL = daylight saving
    TEST_ASSERT(call(BIOS_INT_TIME));

    // Expected: SET on, seconds, minutes, hours, SET off
    TEST_ASSERT_EQ_U32(writes_to(0x71), 5);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 0), 0x82);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 1), 0x07);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 2), 0x59);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 3), 0x23);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 4), 0x03);   // 24-hour, daylight saving, SET off
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(at_caller());
}
TEST_CASE(int1a_03_selects_the_registers_in_order) {
    fresh_ready();
    u8 count_wrong = 0;
    set16(REG_EAX, 0x0300);
    call(BIOS_INT_TIME);

    // Expected: status B read, then status B, seconds, minutes, hours, status B written
    u8 index[6] = {0x0B, 0x0B, 0x00, 0x02, 0x04, 0x0B};
    for(u8 i=0; i<6; i++)
        if(nth_write(0x70, i) != index[i]) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(writes_to(0x70), 6);
}
TEST_CASE(int1a_03_keeps_only_the_interrupt_enables) {
    fresh_ready();
    rtc[0x0B] = 0x7D;                               // every bit but SET and 24-hour
    set16(REG_EAX, 0x0300);
    set16(REG_EDX, 0x0000);                         // DL = 0: no daylight saving
    call(BIOS_INT_TIME);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 0), 0xFD);   // SET on, the rest as it was
    TEST_ASSERT_EQ_U32(nth_write(0x71, 4), 0x62);   // periodic and alarm enables, 24-hour
}
TEST_CASE(int1a_05_sets_the_date) {
    fresh_ready();
    rtc[0x0B] = 0x42;                               // status B: periodic enable, 24-hour

    // Initial values: 2026-12-30
    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x0500);
    set16(REG_ECX, 0x2026);                         // CH = century, CL = year
    set16(REG_EDX, 0x1230);                         // DH = month, DL = day
    TEST_ASSERT(call(BIOS_INT_TIME));

    // Expected: SET on, century, year, month, day, SET off
    TEST_ASSERT_EQ_U32(writes_to(0x71), 6);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 0), 0xC2);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 1), 0x20);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 2), 0x26);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 3), 0x12);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 4), 0x30);
    TEST_ASSERT_EQ_U32(nth_write(0x71, 5), 0x42);   // status B as it was
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(at_caller());
}
TEST_CASE(int1a_05_selects_the_registers_in_order) {
    fresh_ready();
    u8 count_wrong = 0;
    set16(REG_EAX, 0x0500);
    call(BIOS_INT_TIME);

    // Expected: status B read, then status B, century, year, month, day, status B written
    u8 index[7] = {0x0B, 0x0B, 0x32, 0x09, 0x08, 0x07, 0x0B};
    for(u8 i=0; i<7; i++)
        if(nth_write(0x70, i) != index[i]) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(writes_to(0x70), 7);
}

/* ---------------------------------------------------------------- nested interrupts */

#define HOOK_COUNT  0x05F0                          // a byte the counting hook increments
#define HOOK_AX     0x05F2                          // a word the recording hook stores AX in

/* linear address of the guest code a vector is hooked to */
static u32 hook_at(u8 vector) {
    return 0x0600 + (u32) vector * 16;
}
/* point a vector at a few bytes of guest code low in segment 0 */
static void hook(u8 vector, const u8 *code, u8 n) {
    for(u8 i=0; i<n; i++)
        mem_write8(&m.mem, hook_at(vector) + i, code[i]);
    mem_write16(&m.mem, vector * 4, hook_at(vector));
    mem_write16(&m.mem, vector * 4 + 2, 0x0000);
}
/* hook that counts its calls and returns */
static void hook_counter(u8 vector) {
    u8 code[5] = {0xFE, 0x06, 0xF0, 0x05, 0xCF};    // INC BYTE [05F0h], IRET
    hook(vector, code, 5);
}
/* hook that stores AX and returns */
static void hook_recorder(u8 vector) {
    u8 code[4] = {0xA3, 0xF2, 0x05, 0xCF};          // MOV [05F2h],AX, IRET
    hook(vector, code, 4);
}
/* hook that counts its calls and jumps on to the BIOS entry of the vector */
static void hook_chain(u8 vector) {
    u16 old = m.bios.entry_points[vector] - BIOS_ROM_BASE;
    u8 code[9] = {0xFE, 0x06, 0xF0, 0x05, 0xEA, old & 0xFF, old >> 8, 0x00, 0xF0};  // INC, JMP F000h and old
    hook(vector, code, 9);
}
static u8 hook_calls(void) {
    return mem_read8(&m.mem, HOOK_COUNT);
}
/* let the guest run, trapping each stub it reaches, until it is back in the program */
static bool run_to_caller(void) {
    for(u8 i=0; i<64 && !at_caller(); i++) {
        if(bios_is_entry_point(&m.bios, pc())) bios_trap(&m.bios, pc());
        else                                   cpu_step(&m.cpu);
    }
    return at_caller();
}
/* send one scan code through IRQ1 and let any hook run to its end */
static void press_hooked(u8 code) {
    scan(code);
    cpu_deliver_real_mode(&m.cpu, BIOS_INT_KBD_IRQ1);
    run_to_caller();
}
TEST_CASE(int_1b_and_1c_defaults_return_quietly) {
    fresh_ready();
    set32(REG_EAX, 0x12345678);
    TEST_ASSERT(call(BIOS_INT_USER_TICK));
    TEST_ASSERT(at_caller());
    TEST_ASSERT(call(BIOS_INT_CTRL_BREAK));
    TEST_ASSERT(at_caller());
    // Expected
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0x12345678);
    TEST_ASSERT_EQ_U32(m.bios.services_unhandled, 0);       // their own stubs, not the catch-all
    TEST_ASSERT(!bios_vector_hooked(&m.bios, BIOS_INT_USER_TICK));
    TEST_ASSERT(!bios_vector_hooked(&m.bios, BIOS_INT_CTRL_BREAK));
}
TEST_CASE(resume_stubs_are_not_vectors) {
    fresh_ready();
    u16 catch_all = m.bios.entry_points[BIOS_INT_UNHANDLED] - BIOS_ROM_BASE;
    int count_wrong = 0;
    for(u16 v=BIOS_RESUME_FIRST; v<=BIOS_RESUME_IRQ12; v++) {
        if(m.bios.entry_points[v] == 0) count_wrong++;                  // the stub exists
        if(mem_read16(&m.mem, v * 4) != catch_all) count_wrong++;       // but INT n does not reach it
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(vector_hooked_sees_a_changed_entry) {
    fresh_ready();
    TEST_ASSERT(!bios_vector_hooked(&m.bios, BIOS_INT_SYSTEM));
    hook_counter(BIOS_INT_SYSTEM);
    TEST_ASSERT(bios_vector_hooked(&m.bios, BIOS_INT_SYSTEM));
    mem_write16(&m.mem, BIOS_INT_SYSTEM * 4, m.bios.entry_points[BIOS_INT_SYSTEM] - BIOS_ROM_BASE);
    TEST_ASSERT(bios_vector_hooked(&m.bios, BIOS_INT_SYSTEM));          // right offset, wrong segment
    mem_write16(&m.mem, BIOS_INT_SYSTEM * 4 + 2, BIOS_ROM_SEGMENT);
    TEST_ASSERT(!bios_vector_hooked(&m.bios, BIOS_INT_SYSTEM));         // put back
}
TEST_CASE(irq0_calls_a_hooked_int_1c_once_per_tick) {
    fresh_ready();
    hook_counter(BIOS_INT_USER_TICK);
    set32(REG_EAX, 0x12345678);
    for(u8 i=0; i<3; i++) {
        call(BIOS_INT_TIMER_IRQ0);
        TEST_ASSERT(run_to_caller());
    }
    // Expected
    TEST_ASSERT_EQ_U32(hook_calls(), 3);
    TEST_ASSERT_EQ_U32(ticks(), 3);
    TEST_ASSERT_EQ_U32(eoi_count(), 3);
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0x12345678);
}
TEST_CASE(irq0_sends_eoi_after_the_hook_returns) {
    fresh_ready();
    hook_counter(BIOS_INT_USER_TICK);
    set_flag(EFLAGS_IF, true);
    cpu_deliver_real_mode(&m.cpu, BIOS_INT_TIMER_IRQ0);
    bios_trap(&m.bios, pc());
    // Expected
    TEST_ASSERT_EQ_U32(pc(), hook_at(BIOS_INT_USER_TICK));  // parked at the first byte of the hook
    TEST_ASSERT_EQ_U32(ticks(), 1);                         // the tick is counted before the hook
    TEST_ASSERT_EQ_U32(eoi_count(), 0);                     // IRQ0 is still in service
    TEST_ASSERT_EQ_U32(get16(REG_ESP), CALLER_SP - 12);     // two frames, the program's and the hook's
    TEST_ASSERT(!flag(EFLAGS_IF));
    TEST_ASSERT(run_to_caller());
    TEST_ASSERT_EQ_U32(eoi_count(), 1);
    TEST_ASSERT(flag(EFLAGS_IF));                           // the program's own flags are back
}
TEST_CASE(irq0_hook_may_chain_to_the_old_vector) {
    fresh_ready();
    hook_chain(BIOS_INT_USER_TICK);
    call(BIOS_INT_TIMER_IRQ0);
    TEST_ASSERT(run_to_caller());
    // Expected
    TEST_ASSERT_EQ_U32(hook_calls(), 1);
    TEST_ASSERT_EQ_U32(eoi_count(), 1);
    TEST_ASSERT_EQ_U32(m.bios.services_unhandled, 0);
}
TEST_CASE(irq0_behind_a_hooked_int_08_ticks_once) {
    fresh_ready();
    hook_chain(BIOS_INT_TIMER_IRQ0);                // the guest took INT 08h and jumps on to the BIOS
    u8 code[5] = {0xFE, 0x06, 0xF1, 0x05, 0xCF};    // INC BYTE [05F1h], IRET
    hook(BIOS_INT_USER_TICK, code, 5);
    cpu_deliver_real_mode(&m.cpu, BIOS_INT_TIMER_IRQ0);
    TEST_ASSERT(run_to_caller());
    // Expected
    TEST_ASSERT_EQ_U32(hook_calls(), 1);                        // the INT 08h hook ran
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, HOOK_COUNT + 1), 1);   // and one user tick
    TEST_ASSERT_EQ_U32(ticks(), 1);
    TEST_ASSERT_EQ_U32(eoi_count(), 1);
}
TEST_CASE(int15_4f_says_process_the_key) {
    fresh_ready();
    set16(REG_EAX, 0x4F1E);
    set_flag(EFLAGS_CF, false);
    TEST_ASSERT(call(BIOS_INT_SYSTEM));
    // Expected
    TEST_ASSERT(flag(EFLAGS_CF));                   // CF set means go on with this code
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x4F1E);     // AX untouched
    TEST_ASSERT(at_caller());
}
TEST_CASE(irq1_asks_a_hooked_int_15_about_each_code) {
    fresh_ready();
    hook_recorder(BIOS_INT_SYSTEM);
    set32(REG_EAX, 0xCAFE1234);
    press_hooked(0x1E);                             // A pressed
    // Expected
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, HOOK_AX), 0x4F1E);
    TEST_ASSERT_EQ_U32(next_key(), 0x1E61);
    press_hooked(0x9E);                             // releases are asked about too
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, HOOK_AX), 0x4F9E);
    press_hooked(0xE0);                             // and prefixes
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, HOOK_AX), 0x4FE0);
    TEST_ASSERT_EQ_U32(eoi_count(), 3);
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0xCAFE1234); // the interrupted program keeps its AX
    TEST_ASSERT(at_caller());
}
TEST_CASE(irq1_hook_that_only_returns_keeps_the_key) {
    fresh_ready();
    u8 code[1] = {0xCF};                            // IRET
    hook(BIOS_INT_SYSTEM, code, 1);
    set_flag(EFLAGS_CF, false);
    press_hooked(0x1E);
    // Expected
    TEST_ASSERT_EQ_U32(next_key(), 0x1E61);
    TEST_ASSERT(!flag(EFLAGS_CF));                  // the question's CF never reaches the program
}
TEST_CASE(irq1_drops_a_key_the_hook_swallows) {
    fresh_ready();
    u8 code[4] = {0xF8, 0xCA, 0x02, 0x00};          // CLC, RETF 2
    hook(BIOS_INT_SYSTEM, code, 4);
    press_hooked(0x2A);                             // Shift
    press_hooked(0x1E);                             // A
    // Expected
    TEST_ASSERT_EQ_U32(next_key(), 0);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x00);    // not even the modifier got through
    TEST_ASSERT_EQ_U32(eoi_count(), 2);                     // still acknowledged
    TEST_ASSERT(at_caller());
}
TEST_CASE(irq1_uses_the_code_the_hook_returns) {
    fresh_ready();
    u8 code[6] = {0xB0, 0x1E, 0xF9, 0xCA, 0x02, 0x00};      // MOV AL,1Eh, STC, RETF 2
    hook(BIOS_INT_SYSTEM, code, 6);
    set32(REG_EAX, 0xCAFE1234);
    press_hooked(0x30);                             // B goes in
    // Expected
    TEST_ASSERT_EQ_U32(next_key(), 0x1E61);         // A comes out
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0xCAFE1234);
}
TEST_CASE(irq1_hook_may_chain_to_the_bios) {
    fresh_ready();
    hook_chain(BIOS_INT_SYSTEM);
    set32(REG_EAX, 0xCAFE1234);
    press_hooked(0x1E);
    // Expected
    TEST_ASSERT_EQ_U32(hook_calls(), 1);
    TEST_ASSERT_EQ_U32(next_key(), 0x1E61);
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0xCAFE1234);
    TEST_ASSERT_EQ_U32(eoi_count(), 1);
}
TEST_CASE(irq1_ctrl_break_flags_and_empties_the_buffer) {
    fresh_ready();
    u16 key = 0xFFFF;
    press(0x1E);                                    // two keys nobody has read yet
    press(0x30);
    press(0x1D);                                    // Ctrl down
    press_grey(0x46);                               // Break
    // Expected
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_BREAK_FLAG), 0x80);
    TEST_ASSERT_EQ_U32(bios_bda_read16(&m.bios, BDA_KBD_BUF_HEAD), BDA_KBD_BUFFER);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x0000);                // the empty word is all that is left
    TEST_ASSERT(!bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(eoi_count(), 5);
    TEST_ASSERT(at_caller());

    press_grey(0xC6);                               // the release does nothing
    TEST_ASSERT(!bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x04);
}
TEST_CASE(irq1_ctrl_scroll_lock_is_a_break_too) {
    fresh_ready();
    press(0x46);                                    // without Ctrl it is only Scroll Lock
    press(0xC6);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x10);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_BREAK_FLAG), 0x00);

    press(0x1D);                                    // Ctrl down
    press(0x46);
    press(0xC6);
    // Expected
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_BREAK_FLAG), 0x80);
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS1), 0x14);    // the lock state did not flip again
    TEST_ASSERT_EQ_U32(kbd_flags(BDA_KBD_FLAGS2), 0x01);    // only left Ctrl is held
    u16 key = 0xFFFF;
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x0000);
}
TEST_CASE(irq1_ctrl_break_calls_a_hooked_int_1b) {
    fresh_ready();
    u16 key = 0xFFFF;
    hook_counter(BIOS_INT_CTRL_BREAK);
    press(0x1E);
    press(0xE0);
    press(0x46);                                    // stops at the first byte of the hook
    // Expected
    TEST_ASSERT_EQ_U32(pc(), hook_at(BIOS_INT_CTRL_BREAK));
    TEST_ASSERT_EQ_U32(eoi_count(), 3);             // acknowledged before the hook runs
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_BREAK_FLAG), 0x80);
    TEST_ASSERT(!bios_kbd_buffer_pop(&m.bios, &key, true));     // emptied, the word comes after
    TEST_ASSERT(run_to_caller());
    TEST_ASSERT_EQ_U32(hook_calls(), 1);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x0000);
    TEST_ASSERT_EQ_U32(eoi_count(), 3);             // and not a second time
}
TEST_CASE(irq1_break_behind_a_hooked_int_15_nests_twice) {
    fresh_ready();
    u16 key = 0xFFFF;
    hook_recorder(BIOS_INT_SYSTEM);
    hook_counter(BIOS_INT_CTRL_BREAK);
    set32(REG_EAX, 0xCAFE1234);
    press_hooked(0xE0);
    press_hooked(0x46);
    // Expected
    TEST_ASSERT(at_caller());
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, HOOK_AX), 0x4F46);
    TEST_ASSERT_EQ_U32(hook_calls(), 1);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_BREAK_FLAG), 0x80);
    TEST_ASSERT(bios_kbd_buffer_pop(&m.bios, &key, false));
    TEST_ASSERT_EQ_U32(key, 0x0000);
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0xCAFE1234);
    TEST_ASSERT_EQ_U32(eoi_count(), 2);
}

/* ---------------------------------------------------------------- IRQ12, the mouse handler */

#define MOUSE_CODE  0x0520                          // the guest's mouse handler, in segment 0
#define MOUSE_ARGS  0x05E0                          // four words the recording handler stores: status, X, Y, Z

/* end-of-interrupt commands sent to the slave PIC */
static int slave_eoi_count(void) {
    int n = 0;
    for(int i = 0; i < port_log_n; i++)
        if(port_log[i].port == 0xA0 && port_log[i].value == 0x20) n++;
    return n;
}
/* what INT 15h AX=C207h leaves behind: a far procedure at 0000:MOUSE_CODE */
static void mouse_handler(const u8 *code, u8 n) {
    for(u8 i=0; i<n; i++)
        mem_write8(&m.mem, MOUSE_CODE + i, code[i]);
    m.bios.mouse_handler_seg = 0x0000;
    m.bios.mouse_handler_off = MOUSE_CODE;
}
/* handler that stores its four arguments, counts its call and returns */
static void mouse_recorder(void) {
    u8 code[33] = {
        0x55, 0x8B, 0xEC,                           // PUSH BP, MOV BP,SP
        0x8B, 0x46, 0x0C, 0xA3, 0xE0, 0x05,         // MOV AX,[BP+12], MOV [05E0h],AX   status
        0x8B, 0x46, 0x0A, 0xA3, 0xE2, 0x05,         // MOV AX,[BP+10], MOV [05E2h],AX   X
        0x8B, 0x46, 0x08, 0xA3, 0xE4, 0x05,         // MOV AX,[BP+8],  MOV [05E4h],AX   Y
        0x8B, 0x46, 0x06, 0xA3, 0xE6, 0x05,         // MOV AX,[BP+6],  MOV [05E6h],AX   Z
        0xFE, 0x06, 0xF0, 0x05,                     // INC BYTE [05F0h]
        0x5D, 0xCB,                                 // POP BP, RETF
    };
    mouse_handler(code, 33);
}
/* one byte from the mouse through IRQ12, the trap only */
static bool mouse_byte(u8 byte) {
    scan(byte);
    return call(BIOS_INT_MOUSE_IRQ12);
}
/* a whole packet, and the handler run to its end */
static void mouse_packet(u8 status, u8 x, u8 y) {
    mouse_byte(status);
    mouse_byte(x);
    mouse_byte(y);
    run_to_caller();
}

TEST_CASE(irq12_waits_for_a_whole_packet) {
    fresh_ready();
    mouse_recorder();
    port_log_n = 0;
    TEST_ASSERT(mouse_byte(0x09));                  // left button down
    TEST_ASSERT(at_caller());
    TEST_ASSERT(mouse_byte(0x05));
    // Expected
    TEST_ASSERT(at_caller());
    TEST_ASSERT_EQ_U32(hook_calls(), 0);            // two bytes are not a packet
    TEST_ASSERT_EQ_U32(m.bios.mouse_have, 2);
    TEST_ASSERT_EQ_U32(slave_eoi_count(), 2);       // each byte is acknowledged
    TEST_ASSERT_EQ_U32(eoi_count(), 2);
}
TEST_CASE(irq12_calls_the_handler_with_the_packet) {
    fresh_ready();
    mouse_recorder();
    mouse_packet(0x29, 0x05, 0xFD);                 // left button, 5 right, Y negative
    // Expected
    TEST_ASSERT(at_caller());
    TEST_ASSERT_EQ_U32(hook_calls(), 1);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, MOUSE_ARGS + 0), 0x0029);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, MOUSE_ARGS + 2), 0x0005);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, MOUSE_ARGS + 4), 0x00FD);     // the sign stays in the status word
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, MOUSE_ARGS + 6), 0x0000);
    TEST_ASSERT_EQ_U32(m.bios.mouse_have, 0);       // the next byte starts a new packet
}
TEST_CASE(irq12_sends_eoi_after_the_handler_returns) {
    fresh_ready();
    mouse_recorder();
    mouse_byte(0x08);
    mouse_byte(0x00);
    port_log_n = 0;
    mouse_byte(0x00);
    // Expected
    TEST_ASSERT_EQ_U32(pc(), MOUSE_CODE);                   // parked at the first byte of the handler
    TEST_ASSERT_EQ_U32(slave_eoi_count(), 0);               // IRQ12 is still in service
    TEST_ASSERT_EQ_U32(eoi_count(), 0);
    TEST_ASSERT_EQ_U32(get16(REG_ESP), CALLER_SP - 36);     // frame, nine registers, four arguments, far return
    TEST_ASSERT(!flag(EFLAGS_IF));
    TEST_ASSERT(run_to_caller());
    TEST_ASSERT_EQ_U32(slave_eoi_count(), 1);
    TEST_ASSERT_EQ_U32(eoi_count(), 1);
    TEST_ASSERT(flag(EFLAGS_IF));                           // the program's own flags are back
}
TEST_CASE(irq12_keeps_the_programs_registers) {
    fresh_ready();
    u8 code[18] = {
        0xB8, 0xAD, 0xDE,                           // MOV AX,DEADh
        0x8B, 0xD8, 0x8B, 0xC8, 0x8B, 0xD0,         // MOV BX,AX  MOV CX,AX  MOV DX,AX
        0x8B, 0xF0, 0x8B, 0xF8, 0x8B, 0xE8,         // MOV SI,AX  MOV DI,AX  MOV BP,AX
        0x8E, 0xC0,                                 // MOV ES,AX
        0xCB,                                       // RETF
    };
    mouse_handler(code, 18);
    static const u8 regs[7] = {REG_EAX, REG_EBX, REG_ECX, REG_EDX, REG_ESI, REG_EDI, REG_EBP};
    for(u8 i=0; i<7; i++)
        set16(regs[i], 0x1100 + i);
    segment_load_real_mode(&m.cpu, SEG_ES, 0x4000);
    mouse_packet(0x08, 0x01, 0x01);
    // Expected
    int count_wrong = 0;
    for(u8 i=0; i<7; i++)
        if(get16(regs[i]) != 0x1100 + i) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_ES].selector, 0x4000);
    TEST_ASSERT(at_caller());
}
TEST_CASE(irq12_without_a_handler_drops_the_packet) {
    fresh_ready();
    port_log_n = 0;
    TEST_ASSERT(mouse_byte(0x08));
    TEST_ASSERT(mouse_byte(0x01));
    TEST_ASSERT(mouse_byte(0x01));
    // Expected
    TEST_ASSERT(at_caller());                       // nothing was entered
    TEST_ASSERT_EQ_U32(m.bios.mouse_have, 0);
    TEST_ASSERT_EQ_U32(slave_eoi_count(), 3);
    TEST_ASSERT_EQ_U32(eoi_count(), 3);
}
TEST_CASE(irq12_drops_a_byte_that_cannot_start_a_packet) {
    fresh_ready();
    mouse_recorder();
    port_log_n = 0;
    TEST_ASSERT(mouse_byte(0x01));                  // bit 3 clear: the tail of a packet that lost its head
    TEST_ASSERT_EQ_U32(m.bios.mouse_have, 0);
    TEST_ASSERT_EQ_U32(slave_eoi_count(), 1);       // still acknowledged
    mouse_packet(0x0A, 0x02, 0x03);                 // right button
    // Expected
    TEST_ASSERT_EQ_U32(hook_calls(), 1);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, MOUSE_ARGS + 0), 0x000A);     // back in step
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, MOUSE_ARGS + 2), 0x0002);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, MOUSE_ARGS + 4), 0x0003);
}
TEST_CASE(irq12_with_nothing_waiting_only_acknowledges) {
    fresh_ready();
    mouse_recorder();
    scan(0x1E);                                     // a keyboard byte, not the mouse's to take
    int count_wrong = 0;
    static const u8 status[3] = {0x00, 0x01, 0x20}; // empty, keyboard byte, mouse flag without a byte
    for(u8 i=0; i<3; i++) {
        kbc_status = status[i];
        port_log_n = 0;
        if(!call(BIOS_INT_MOUSE_IRQ12)) count_wrong++;
        if(!at_caller()) count_wrong++;
        if(slave_eoi_count() != 1 || eoi_count() != 1) count_wrong++;
    }
    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(scan_pos, 0);                // port 60h was never read
    TEST_ASSERT_EQ_U32(m.bios.mouse_have, 0);
    TEST_ASSERT_EQ_U32(hook_calls(), 0);
}

/* ---------------------------------------------------------------- INT 15h AH=C2h, the mouse services */

static const IRQLine line1  = { fake_set_irq, NULL, 1 };
static const IRQLine line12 = { fake_set_irq, NULL, 12 };

static void no_a20(void *ctx, bool enabled) {
    (void) ctx;
    (void) enabled;
}
static void no_reset(void *ctx) {
    (void) ctx;
}
/* after POST, with the real keyboard controller and its mouse behind ports 60h and 64h */
static void fresh_mouse(void) {
    fresh_ready();
    iobus_unregister(&m.io, 0x60, 1);
    iobus_unregister(&m.io, 0x64, 1);
    kbd_init(&m.kbd, &line1, &line12, no_a20, no_reset, NULL);
    kbd_reset(&m.kbd);
    iobus_register(&m.io, 0x60, 1, kbd_io_read, kbd_io_write, &m.kbd, "KBD");
    iobus_register(&m.io, 0x64, 1, kbd_io_read, kbd_io_write, &m.kbd, "KBD");
}
/* INT 15h AX=C2xxh with BH set, true when it came back to the caller */
static bool mouse_service(u8 function, u8 bh) {
    set16(REG_EAX, 0xC200 | function);
    set8(REG_BH, bh);
    return call(BIOS_INT_SYSTEM) && at_caller();
}
/* true when the last service returned this status, with CF telling the same story */
static bool mouse_status(u8 status) {
    return get8(REG_AH) == status && flag(EFLAGS_CF) == (status != 0x00);
}
/* what INT 15h AX=C207h does for a handler at 0000:MOUSE_CODE */
static void mouse_handler_set(void) {
    m.bios.mouse_handler_seg = 0x0000;
    m.bios.mouse_handler_off = MOUSE_CODE;
}

TEST_CASE(int15_c205_resets_the_mouse) {
    fresh_mouse();
    // Initial values
    m.kbd.mouse.enabled = true;
    m.kbd.mouse.sample_rate = 40;
    m.kbd.command_byte |= KBD_CMDBYTE_AUX_INT;
    m.bios.mouse_have = 2;
    set_flag(EFLAGS_CF, true);
    TEST_ASSERT(mouse_service(0x05, 3));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT(!m.kbd.mouse.enabled);
    TEST_ASSERT_EQ_U32(m.kbd.mouse.sample_rate, 100);
    TEST_ASSERT(!(m.kbd.command_byte & KBD_CMDBYTE_AUX_INT));   // a reset mouse interrupts nobody
    TEST_ASSERT_EQ_U32(m.bios.mouse_have, 0);
    TEST_ASSERT(!kbd_has_pending_output(&m.kbd));               // every reply byte was taken
}
TEST_CASE(int15_c205_takes_three_byte_packets_only) {
    int count_wrong = 0;
    static const u8 sizes[6] = {0, 1, 2, 4, 8, 0xFF};
    for(u8 i=0; i<6; i++) {
        fresh_mouse();
        m.kbd.mouse.sample_rate = 40;
        if(!mouse_service(0x05, sizes[i])) count_wrong++;
        if(!mouse_status(0x02)) count_wrong++;
        if(m.kbd.mouse.sample_rate != 40) count_wrong++;    // the mouse was not reset
    }
    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int15_c201_returns_the_self_test_and_the_id) {
    fresh_mouse();
    // Initial values
    m.kbd.mouse.enabled = true;
    m.kbd.command_byte |= KBD_CMDBYTE_AUX_INT;
    set16(REG_EBX, 0x1234);
    TEST_ASSERT(mouse_service(0x01, 0x12));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x00AA);     // BH the id, BL the self-test result
    TEST_ASSERT(!m.kbd.mouse.enabled);
    TEST_ASSERT(!(m.kbd.command_byte & KBD_CMDBYTE_AUX_INT));
    TEST_ASSERT(!kbd_has_pending_output(&m.kbd));
}
TEST_CASE(int15_c207_stores_the_handler) {
    fresh_mouse();
    segment_load_real_mode(&m.cpu, SEG_ES, 0x1234);
    set16(REG_EBX, 0x5678);
    set16(REG_EAX, 0xC207);
    TEST_ASSERT(call(BIOS_INT_SYSTEM));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT_EQ_U32(m.bios.mouse_handler_seg, 0x1234);
    TEST_ASSERT_EQ_U32(m.bios.mouse_handler_off, 0x5678);
    TEST_ASSERT(at_caller());
}
TEST_CASE(int15_c207_null_pointer_removes_the_handler) {
    fresh_mouse();
    mouse_handler_set();
    set16(REG_EBX, 0x0000);                         // ES is already 0
    set16(REG_EAX, 0xC207);
    TEST_ASSERT(call(BIOS_INT_SYSTEM));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT_EQ_U32(m.bios.mouse_handler_seg, 0x0000);
    TEST_ASSERT_EQ_U32(m.bios.mouse_handler_off, 0x0000);
    TEST_ASSERT(mouse_service(0x00, 1));
    TEST_ASSERT(mouse_status(0x05));                // so enabling is refused again
}
TEST_CASE(int15_c200_without_a_handler_is_refused) {
    fresh_mouse();
    port_log_n = 0;
    TEST_ASSERT(mouse_service(0x00, 1));
    // Expected
    TEST_ASSERT(mouse_status(0x05));
    TEST_ASSERT(!m.kbd.mouse.enabled);
    TEST_ASSERT(!(m.kbd.command_byte & KBD_CMDBYTE_AUX_INT));
    TEST_ASSERT_EQ_U32(writes_to(0xA1), 0);         // IRQ12 stays masked
}
TEST_CASE(int15_c200_enables_the_mouse) {
    fresh_mouse();
    mouse_handler_set();
    m.kbd.command_byte |= KBD_CMDBYTE_AUX_DIS;
    m.bios.mouse_have = 1;
    port_log_n = 0;
    TEST_ASSERT(mouse_service(0x00, 1));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT(m.kbd.mouse.enabled);
    TEST_ASSERT(m.kbd.command_byte & KBD_CMDBYTE_AUX_INT);
    TEST_ASSERT(!(m.kbd.command_byte & KBD_CMDBYTE_AUX_DIS));
    TEST_ASSERT(m.kbd.command_byte & KBD_CMDBYTE_KBD_INT);      // the keyboard's bits are not touched
    TEST_ASSERT_EQ_U32(nth_write(0xA1, 0), 0xEF);               // IRQ12 open on the slave, FFh before
    TEST_ASSERT_EQ_U32(nth_write(0x21, 0), 0xB8);               // and the cascade line on the master
    TEST_ASSERT_EQ_U32(m.bios.mouse_have, 0);
    TEST_ASSERT(!kbd_has_pending_output(&m.kbd));
}
TEST_CASE(int15_c200_opens_a_masked_cascade_line) {
    fresh_mouse();
    mouse_handler_set();
    pic_mask = 0xBC;                                // a program masked IRQ2
    port_log_n = 0;
    TEST_ASSERT(mouse_service(0x00, 1));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT_EQ_U32(nth_write(0x21, 0), 0xB8);
}
TEST_CASE(int15_c200_disables_the_mouse) {
    fresh_mouse();
    mouse_handler_set();
    TEST_ASSERT(mouse_service(0x00, 1));
    m.bios.mouse_have = 2;
    TEST_ASSERT(mouse_service(0x00, 0));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT(!m.kbd.mouse.enabled);
    TEST_ASSERT(!(m.kbd.command_byte & KBD_CMDBYTE_AUX_INT));
    TEST_ASSERT_EQ_U32(m.bios.mouse_have, 0);
    TEST_ASSERT_EQ_U32(m.bios.mouse_handler_off, MOUSE_CODE);   // the handler stays for the next enable
}
TEST_CASE(int15_c200_refuses_a_switch_above_one) {
    fresh_mouse();
    mouse_handler_set();
    TEST_ASSERT(mouse_service(0x00, 2));
    // Expected
    TEST_ASSERT(mouse_status(0x02));
    TEST_ASSERT(!m.kbd.mouse.enabled);
}
TEST_CASE(int15_c202_sets_the_sample_rate) {
    fresh_mouse();
    int count_wrong = 0;
    static const u8 rates[7] = {10, 20, 40, 60, 80, 100, 200};
    for(u8 i=0; i<7; i++) {
        if(!mouse_service(0x02, i)) count_wrong++;
        if(!mouse_status(0x00)) count_wrong++;
        if(m.kbd.mouse.sample_rate != rates[i]) count_wrong++;
        if(kbd_has_pending_output(&m.kbd)) count_wrong++;
    }
    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT(mouse_service(0x02, 7));            // no eighth rate
    TEST_ASSERT(mouse_status(0x02));
    TEST_ASSERT_EQ_U32(m.kbd.mouse.sample_rate, 200);
}
TEST_CASE(int15_c203_sets_the_resolution) {
    fresh_mouse();
    int count_wrong = 0;
    for(u8 i=0; i<4; i++) {
        if(!mouse_service(0x03, i)) count_wrong++;
        if(!mouse_status(0x00)) count_wrong++;
        if(m.kbd.mouse.resolution != i) count_wrong++;
        if(kbd_has_pending_output(&m.kbd)) count_wrong++;
    }
    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT(mouse_service(0x03, 4));
    TEST_ASSERT(mouse_status(0x02));
    TEST_ASSERT_EQ_U32(m.kbd.mouse.resolution, 3);
}
TEST_CASE(int15_c204_returns_the_device_id) {
    fresh_mouse();
    set16(REG_EBX, 0xFF77);
    TEST_ASSERT(mouse_service(0x04, 0xFF));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x0077);     // BH the id of a plain mouse, BL untouched
    TEST_ASSERT(!kbd_has_pending_output(&m.kbd));
}
TEST_CASE(int15_c206_00_returns_the_mouse_state) {
    fresh_mouse();
    // Initial values
    m.kbd.mouse.enabled = true;
    m.kbd.mouse.scaling_2to1 = true;
    m.kbd.mouse.buttons = 0x01;                     // left
    m.kbd.mouse.resolution = 3;
    m.kbd.mouse.sample_rate = 60;
    TEST_ASSERT(mouse_service(0x06, 0));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT_EQ_U32(get8(REG_BL), 0x34);         // enabled, scaling 2 to 1, left button
    TEST_ASSERT_EQ_U32(get8(REG_CL), 3);
    TEST_ASSERT_EQ_U32(get8(REG_DL), 60);
    TEST_ASSERT(!kbd_has_pending_output(&m.kbd));
}
TEST_CASE(int15_c206_sets_the_scaling) {
    fresh_mouse();
    TEST_ASSERT(mouse_service(0x06, 2));
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT(m.kbd.mouse.scaling_2to1);
    TEST_ASSERT(mouse_service(0x06, 1));
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT(!m.kbd.mouse.scaling_2to1);
    // Expected
    TEST_ASSERT(mouse_service(0x06, 3));            // no third scaling
    TEST_ASSERT(mouse_status(0x02));
    TEST_ASSERT(!kbd_has_pending_output(&m.kbd));
}
TEST_CASE(int15_c2_unknown_function_fails) {
    int count_wrong = 0;
    static const u8 functions[3] = {0x08, 0x09, 0xFF};
    for(u8 i=0; i<3; i++) {
        fresh_mouse();
        if(!mouse_service(functions[i], 0)) count_wrong++;
        if(!mouse_status(0x01)) count_wrong++;
    }
    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int15_c2_puts_the_command_byte_back) {
    fresh_mouse();
    int count_wrong = 0;
    static const u8 functions[5] = {0x02, 0x03, 0x04, 0x06, 0x08};     // none of them changes the mouse interrupt
    static const u8 bytes[2] = {0x45, 0x67};        // mouse interrupt off and port open, then on and port closed
    for(u8 i=0; i<5; i++)
        for(u8 j=0; j<2; j++) {
            m.kbd.command_byte = bytes[j];
            if(!mouse_service(functions[i], 0)) count_wrong++;
            if(m.kbd.command_byte != bytes[j]) count_wrong++;
        }
    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(int15_c2_works_with_the_mouse_port_closed) {
    fresh_mouse();
    m.kbd.command_byte |= KBD_CMDBYTE_AUX_DIS;
    TEST_ASSERT(mouse_service(0x02, 2));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT_EQ_U32(m.kbd.mouse.sample_rate, 40);
}
TEST_CASE(int15_c2_drops_mouse_bytes_left_from_before) {
    fresh_mouse();
    // Initial values
    m.kbd.mouse.enabled = true;
    kbd_mouse_event(&m.kbd, 5, 0, 0);               // a packet nobody collected
    m.bios.mouse_have = 1;
    set16(REG_EBX, 0xFF00);
    TEST_ASSERT(mouse_service(0x04, 0xFF));
    // Expected
    TEST_ASSERT(mouse_status(0x00));
    TEST_ASSERT_EQ_U32(get8(REG_BH), 0x00);         // the id, not a byte of the old packet
    TEST_ASSERT_EQ_U32(m.bios.mouse_have, 0);
    TEST_ASSERT(!kbd_has_pending_output(&m.kbd));
}
TEST_CASE(int15_c2_leaves_a_waiting_key_alone) {
    fresh_mouse();
    kbd_push_scancode(&m.kbd, 0x1E);                // a key IRQ1 has not collected yet
    TEST_ASSERT(mouse_service(0x02, 2));
    // Expected
    TEST_ASSERT(mouse_status(0x03));
    TEST_ASSERT_EQ_U32(m.kbd.mouse.sample_rate, 100);       // nothing reached the mouse
    TEST_ASSERT_EQ_U32(io_read(&m.io, 0x60, SIZE_BYTE), 0x1E);
}

/* ---------------------------------------------------------------- INT 13h, IRQ6, INT 19h */

TEST_CASE(int13_00_01_reset_and_last_status) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x0000);
    set8(REG_DL, 0x00);
    TEST_ASSERT(call(BIOS_INT_DISK));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(at_caller());

    // there is no hard disk: resetting drive 80h fails, and that status stays out of the floppy byte
    set16(REG_EAX, 0x0000);
    set8(REG_DL, 0x80);
    call(BIOS_INT_DISK);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_HD_STATUS), 0x01);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    set16(REG_EAX, 0x0100);
    set8(REG_DL, 0x00);
    call(BIOS_INT_DISK);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    eject_disk();
}
TEST_CASE(int13_02_reads_one_sector) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    set_flag(EFLAGS_CF, true);
    read_sectors(0, 0, 2, 1, 0x1000, 0x0200);       // LBA 1 to 1000:0200
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);            // sectors transferred
    TEST_ASSERT(memory_holds_sector(0x10200, 1));
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x101FF), 0x00);               // nothing before the buffer
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x10400), 0x00);               // nothing after it
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    TEST_ASSERT(at_caller());
    eject_disk();
}
TEST_CASE(int13_02_decodes_cylinder_head_sector) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    read_sectors(2, 1, 5, 1, 0x1000, 0x0000);       // (2 * 2 + 1) * 18 + 4
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(memory_holds_sector(0x10000, 94));
    read_sectors(79, 1, 18, 1, 0x1000, 0x0000);     // the very last sector of the disk
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(memory_holds_sector(0x10000, 2879));
    eject_disk();
}
TEST_CASE(int13_02_runs_across_heads_and_cylinders) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    read_sectors(0, 0, 18, 3, 0x1000, 0x0000);      // last sector of head 0, then head 1
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AL), 3);
    TEST_ASSERT(memory_holds_sector(0x10000, 17));
    TEST_ASSERT(memory_holds_sector(0x10200, 18));
    TEST_ASSERT(memory_holds_sector(0x10400, 19));
    read_sectors(0, 1, 18, 2, 0x1000, 0x0000);      // last sector of cylinder 0, then cylinder 1
    TEST_ASSERT_EQ_U32(get8(REG_AL), 2);
    TEST_ASSERT(memory_holds_sector(0x10000, 35));
    TEST_ASSERT(memory_holds_sector(0x10200, 36));
    // a buffer that ends exactly at the top of the segment is fine
    read_sectors(0, 0, 1, 2, 0x1000, 0xFC00);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(memory_holds_sector(0x1FE00, 1));
    eject_disk();
}
TEST_CASE(int13_02_reports_errors) {
    fresh_ready();
    // empty drive: not ready
    read_sectors(0, 0, 1, 1, 0x1000, 0x0000);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x80);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x80);

    insert_disk(SIZE_144M, false);
    read_sectors(0, 0, 0, 1, 0x1000, 0x0000);       // sectors are numbered from 1
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0);
    read_sectors(0, 0, 19, 1, 0x1000, 0x0000);      // 18 per track
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    read_sectors(0, 2, 1, 1, 0x1000, 0x0000);       // 2 heads
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    read_sectors(80, 0, 1, 1, 0x1000, 0x0000);      // 80 cylinders
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    read_sectors(256, 0, 1, 1, 0x1000, 0x0000);     // cylinder bits 9-8 from CL are not dropped
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    read_sectors(0, 0, 1, 0, 0x1000, 0x0000);       // zero sectors
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    read_sectors(0, 0, 1, 2, 0x1000, 0xFE00);       // would run past the end of the segment
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x09);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x1FE00), 0x00);

    // running off the end of the disk: what was read is reported
    read_sectors(79, 1, 18, 2, 0x1000, 0x0000);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);
    TEST_ASSERT(memory_holds_sector(0x10000, 2879));

    // a good read afterwards clears the status again
    read_sectors(0, 0, 1, 1, 0x1000, 0x0000);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    eject_disk();
}
TEST_CASE(int13_08_reports_1440k_geometry) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    set_flag(EFLAGS_CF, true);
    set16(REG_EAX, 0x08FF);
    set16(REG_EBX, 0xFFFF);
    set8(REG_DL, 0x00);
    TEST_ASSERT(call(BIOS_INT_DISK));
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get16(REG_EAX), 0x0000);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x0004);     // BL = drive type 4: 1.44 MB
    TEST_ASSERT_EQ_U32(get8(REG_CH), 79);           // highest cylinder
    TEST_ASSERT_EQ_U32(get8(REG_CL), 18);           // sectors per track, cylinder bits 9-8 clear
    TEST_ASSERT_EQ_U32(get8(REG_DH), 1);            // highest head
    TEST_ASSERT_EQ_U32(get8(REG_DL), 1);            // number of drives
    // ES:DI -> the same diskette parameter table vector 1Eh points at
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_ES].selector, mem_read16(&m.mem, BIOS_INT_DISKETTE_PARMS * 4 + 2));
    TEST_ASSERT_EQ_U32(get16(REG_EDI), mem_read16(&m.mem, BIOS_INT_DISKETTE_PARMS * 4));
    TEST_ASSERT(at_caller());

    // a drive that does not exist
    set16(REG_EAX, 0x0800);
    set8(REG_DL, 0x80);
    call(BIOS_INT_DISK);
    TEST_ASSERT(flag(EFLAGS_CF));
    eject_disk();
}
TEST_CASE(int13_41_extensions_are_absent) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    set16(REG_EAX, 0x4100);
    set16(REG_EBX, 0x55AA);
    set8(REG_DL, 0x00);
    TEST_ASSERT(call(BIOS_INT_DISK));
    TEST_ASSERT(flag(EFLAGS_CF));                   // GRUB falls back to CHS
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x55AA);     // not flipped to AA55h
    // so does any function that is not there
    set16(REG_EAX, 0x7700);
    call(BIOS_INT_DISK);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    eject_disk();
}
/* INT 13h function ah on drive dl */
static bool disk_call(u8 ah, u8 dl) {
    set8(REG_AH, ah);
    set8(REG_DL, dl);
    return call(BIOS_INT_DISK);
}
TEST_CASE(int13_15_reports_a_floppy_with_change_line) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    set_flag(EFLAGS_CF, true);
    set8(REG_AL, 0x5A);
    set16(REG_ECX, 0x1234);
    set16(REG_EDX, 0x5600);

    // Expected
    TEST_ASSERT(disk_call(0x15, 0x00));
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x02);         // floppy with change line
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0x5A);
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x1234);     // no sector count for a floppy
    TEST_ASSERT_EQ_U32(get16(REG_EDX), 0x5600);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    TEST_ASSERT(at_caller());
    eject_disk();
}
TEST_CASE(int13_15_an_empty_drive_still_exists) {
    // Initial values
    fresh_ready();
    set_flag(EFLAGS_CF, true);

    // Expected
    TEST_ASSERT(disk_call(0x15, 0x00));
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x02);         // the drive is fitted, with or without a disk
}
TEST_CASE(int13_15_reports_no_such_drive) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    u8 dl_values[6] = {0x01, 0x02, 0x7F, 0x80, 0x81, 0xFF};

    int count_wrong = 0;
    for(u8 i=0; i<6; i++) {
        set_flag(EFLAGS_CF, true);
        disk_call(0x15, dl_values[i]);
        if(get8(REG_AH) != 0x00 || flag(EFLAGS_CF))
            count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);             // AH=00h with CF clear is "no such drive"
    eject_disk();
}
TEST_CASE(int13_15_follows_the_cmos_drive_types) {
    // Initial values
    fresh_ready();
    cmos_set_floppy_types(&m.cmos, 0, 4);           // no drive A, drive B is 1.44 MB

    // Expected
    TEST_ASSERT(disk_call(0x15, 0x01));
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x02);
    TEST_ASSERT(disk_call(0x15, 0x00));
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
}
TEST_CASE(int13_15_leaves_success_as_the_last_status) {
    // Initial values
    fresh_ready();
    disk_call(0x41, 0x00);                          // no extensions: leaves status 01h
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x01);
    disk_call(0x15, 0x00);

    // Expected
    TEST_ASSERT(disk_call(0x01, 0x00));
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);         // not the old error, not the type code
}
TEST_CASE(int13_16_reports_a_change_until_reset) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);

    // Expected
    TEST_ASSERT(disk_call(0x16, 0x00));
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x06);         // changed since the insert
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x06);
    TEST_ASSERT(at_caller());

    // asking again, or reading a sector, does not clear it
    disk_call(0x16, 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x06);
    read_sectors(0, 0, 1, 1, 0x1000, 0x0000);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    disk_call(0x16, 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x06);

    // a reset of the drive does
    disk_call(0x00, 0x00);
    disk_call(0x16, 0x00);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    eject_disk();
}
TEST_CASE(int13_16_an_empty_drive_reports_a_change) {
    // Initial values
    fresh_ready();

    // Expected
    disk_call(0x16, 0x00);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x06);

    // a reset cannot clear it while the drive is empty
    disk_call(0x00, 0x00);
    disk_call(0x16, 0x00);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x06);
}
TEST_CASE(int13_16_reports_a_missing_drive) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    u8 dl_values[4] = {0x01, 0x02, 0x03, 0x7F};     // 80h and up are fixed disks, which have no change line

    int count_wrong = 0;
    for(u8 i=0; i<4; i++) {
        set_flag(EFLAGS_CF, false);
        disk_call(0x16, dl_values[i]);
        if(get8(REG_AH) != 0x80 || !flag(EFLAGS_CF))
            count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);             // 80h is "drive not ready or not present"
    eject_disk();
}
TEST_CASE(int13_16_reports_a_swap_after_reset) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    disk_call(0x00, 0x00);
    disk_call(0x16, 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);

    // Expected
    eject_disk();
    disk_call(0x16, 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x06);         // the disk was taken out
    insert_disk(SIZE_144M, false);
    disk_call(0x16, 0x00);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x06);         // another one was put in
    eject_disk();
}
TEST_CASE(int13_00_reset_clears_only_the_drive_in_dl) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);

    // Expected
    disk_call(0x00, 0x01);
    disk_call(0x16, 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x06);         // drive B was reset, not drive A
    disk_call(0x00, 0x80);
    disk_call(0x16, 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x06);
    disk_call(0x00, 0x00);
    disk_call(0x16, 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    eject_disk();
}
TEST_CASE(irq6_marks_the_interrupt_and_acknowledges) {
    fresh_ready();
    bios_bda_write8(&m.bios, BDA_FLOPPY_RECAL, 0x01);
    set32(REG_EAX, 0x0BADF00D);
    TEST_ASSERT(call(BIOS_INT_FLOPPY_IRQ6));
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_RECAL), 0x81);    // bit 7 set, the rest kept
    TEST_ASSERT_EQ_U32(eoi_count(), 1);
    TEST_ASSERT_EQ_U32(get32(REG_EAX), 0x0BADF00D);
    TEST_ASSERT(at_caller());
}
TEST_CASE(int19_from_a_guest_boots_without_returning) {
    fresh_ready();
    insert_disk(SIZE_144M, true);
    set8(REG_DL, 0x55);
    TEST_ASSERT(call(BIOS_INT_BOOTSTRAP));
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_CS].selector, BIOS_BOOT_SEGMENT);
    TEST_ASSERT_EQ_U32(m.cpu.eip, BIOS_BOOT_OFFSET);                    // no IRET back to the caller
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x00);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, 0x7DFE), BIOS_BOOT_SIGNATURE);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C00 + 100), pattern(0, 100));
    TEST_ASSERT(!m.cpu.halted);
    eject_disk();
}
/* INT 13h function ah on count sectors at C/H/S of drive A with the buffer at ES and BX */
static bool chs_call(u8 ah, u16 cyl, u8 head, u8 sector, u8 count, u16 es, u16 bx) {
    segment_load_real_mode(&m.cpu, SEG_ES, es);
    set16(REG_EBX, bx);
    set8(REG_AH, ah);
    set8(REG_AL, count);
    set8(REG_CH, cyl & 0xFF);
    set8(REG_CL, (u8) (sector | ((cyl >> 8) << 6)));
    set8(REG_DH, head);
    set8(REG_DL, 0x00);
    return call(BIOS_INT_DISK);
}
/* fill one sector of guest memory at addr with value */
static void fill_memory(u32 addr, u8 value) {
    for(u32 i=0; i<512; i++)
        mem_write8(&m.mem, addr + i, value);
}
/* true if sector lba of the host image file holds value in every byte */
static bool image_holds(u32 lba, u8 value) {
    u8 sector[512];
    FILE *f = fopen(image_path, "rb");
    temp_seek(f, (u64) lba * 512);
    size_t n = fread(sector, 1, 512, f);
    fclose(f);
    for(u32 i=0; i<512; i++)
        if(n != 512 || sector[i] != value) return false;
    return true;
}
/* true if sector lba of the host image file still holds what insert_disk wrote */
static bool image_untouched(u32 lba) {
    u8 sector[512];
    FILE *f = fopen(image_path, "rb");
    temp_seek(f, (u64) lba * 512);
    size_t n = fread(sector, 1, 512, f);
    fclose(f);
    for(u32 i=0; i<512; i++)
        if(n != 512 || sector[i] != pattern(lba, i)) return false;
    return true;
}
/* put the same image back in drive A as a write protected disk */
static void protect_disk(void) {
    fdc_attach_image(&m.fdc, 0, image_path, true);
}
TEST_CASE(int13_03_writes_one_sector) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    fill_memory(0x10200, 0xE5);
    set_flag(EFLAGS_CF, true);

    TEST_ASSERT(chs_call(0x03, 0, 0, 3, 1, 0x1000, 0x0200));    // LBA 2 from 1000h 0200h

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);            // sectors transferred
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    TEST_ASSERT(image_holds(2, 0xE5));
    TEST_ASSERT(image_untouched(1));                // nothing before the sector
    TEST_ASSERT(image_untouched(3));                // nothing after it
    TEST_ASSERT(at_caller());
    eject_disk();
}
TEST_CASE(int13_03_runs_across_heads_and_cylinders) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    fill_memory(0x10000, 0x11);
    fill_memory(0x10200, 0x22);
    fill_memory(0x10400, 0x33);

    // last sector of head 0 then two sectors of head 1
    chs_call(0x03, 0, 0, 18, 3, 0x1000, 0x0000);

    // Expected
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 3);
    TEST_ASSERT(image_holds(17, 0x11));
    TEST_ASSERT(image_holds(18, 0x22));
    TEST_ASSERT(image_holds(19, 0x33));
    TEST_ASSERT(image_untouched(16));
    TEST_ASSERT(image_untouched(20));

    // last sector of cylinder 0 then the first of cylinder 1
    chs_call(0x03, 0, 1, 18, 2, 0x1000, 0x0200);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 2);
    TEST_ASSERT(image_holds(35, 0x22));
    TEST_ASSERT(image_holds(36, 0x33));
    eject_disk();
}
TEST_CASE(int13_03_then_02_reads_back_what_was_written) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    fill_memory(0x10000, 0x5A);
    chs_call(0x03, 40, 1, 9, 1, 0x1000, 0x0000);

    read_sectors(40, 1, 9, 1, 0x2000, 0x0000);

    // Expected
    u32 count_wrong = 0;
    for(u32 i=0; i<512; i++)
        if(mem_read8(&m.mem, 0x20000 + i) != 0x5A) count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    eject_disk();
}
TEST_CASE(int13_03_refuses_a_protected_disk) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    protect_disk();
    fill_memory(0x10000, 0xE5);

    TEST_ASSERT(chs_call(0x03, 0, 0, 2, 1, 0x1000, 0x0000));

    // Expected
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x03);         // write protected
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0);            // no sector was moved
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x03);
    TEST_ASSERT(image_untouched(1));
    TEST_ASSERT(at_caller());

    // the disk can still be read and verified
    read_sectors(0, 0, 2, 1, 0x2000, 0x0000);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(memory_holds_sector(0x20000, 1));
    chs_call(0x04, 0, 0, 2, 1, 0x1000, 0x0000);
    TEST_ASSERT(!flag(EFLAGS_CF));
    eject_disk();
}
TEST_CASE(int13_03_reports_errors) {
    // Initial values
    fresh_ready();
    fill_memory(0x10000, 0xE5);
    fill_memory(0x10200, 0xE5);

    // empty drive
    chs_call(0x03, 0, 0, 1, 1, 0x1000, 0x0000);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x80);

    insert_disk(SIZE_144M, false);
    chs_call(0x03, 0, 0, 0, 1, 0x1000, 0x0000);     // sectors are numbered from 1
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0);
    chs_call(0x03, 0, 0, 19, 1, 0x1000, 0x0000);    // 18 per track
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    chs_call(0x03, 0, 2, 1, 1, 0x1000, 0x0000);     // 2 heads
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    chs_call(0x03, 256, 0, 2, 1, 0x1000, 0x0000);   // cylinder bits 9 and 8 from CL are not dropped
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT(image_untouched(1));
    chs_call(0x03, 0, 0, 1, 0, 0x1000, 0x0000);     // zero sectors
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    chs_call(0x03, 0, 0, 2, 2, 0x1000, 0xFE00);     // would run past the end of the segment
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x09);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0);
    TEST_ASSERT(image_untouched(1));

    // running off the end of the disk writes what fits and reports it
    chs_call(0x03, 79, 1, 18, 2, 0x1000, 0x0000);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);
    TEST_ASSERT(image_holds(2879, 0xE5));

    // a good write afterwards clears the status again
    chs_call(0x03, 0, 0, 1, 1, 0x1000, 0x0000);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    eject_disk();
}
TEST_CASE(int13_04_verifies_without_moving_data) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    fill_memory(0x10000, 0xE5);
    set_flag(EFLAGS_CF, true);

    TEST_ASSERT(chs_call(0x04, 0, 0, 18, 3, 0x1000, 0x0000));

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 3);            // sectors verified
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    TEST_ASSERT(image_untouched(17));               // the disk is not written
    TEST_ASSERT(image_untouched(18));
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x10000), 0xE5);       // the buffer is not written
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x101FF), 0xE5);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x10200), 0x00);
    TEST_ASSERT(at_caller());
    eject_disk();
}
TEST_CASE(int13_04_reports_errors) {
    // Initial values
    fresh_ready();

    // empty drive
    chs_call(0x04, 0, 0, 1, 1, 0x1000, 0x0000);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x80);

    insert_disk(SIZE_144M, false);
    chs_call(0x04, 0, 0, 0, 1, 0x1000, 0x0000);     // sectors are numbered from 1
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0);
    chs_call(0x04, 80, 0, 1, 1, 0x1000, 0x0000);    // 80 cylinders
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    chs_call(0x04, 0, 0, 1, 0, 0x1000, 0x0000);     // zero sectors
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    chs_call(0x04, 0, 0, 1, 2, 0x1000, 0xFE00);     // the segment check applies though no data moves
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x09);

    // running off the end of the disk reports what was verified
    chs_call(0x04, 79, 1, 18, 2, 0x1000, 0x0000);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);
    eject_disk();
}
/* the address fields of a whole track at 1000h 0200h, sectors 1 to count in order */
static void address_fields(u8 cyl, u8 head, u8 count) {
    for(u8 i=0; i<count; i++) {
        mem_write8(&m.mem, 0x10200 + i * 4 + 0, cyl);
        mem_write8(&m.mem, 0x10200 + i * 4 + 1, head);
        mem_write8(&m.mem, 0x10200 + i * 4 + 2, i + 1);     // sector number
        mem_write8(&m.mem, 0x10200 + i * 4 + 3, 0x02);      // 512 bytes
    }
}
/* INT 13h AH=05h: format cyl, head of drive A from the count address fields at 1000h 0200h */
static bool format_call(u8 cyl, u8 head, u8 count) {
    segment_load_real_mode(&m.cpu, SEG_ES, 0x1000);
    set16(REG_EBX, 0x0200);
    set8(REG_AH, 0x05);
    set8(REG_AL, count);
    set8(REG_CH, cyl);
    set8(REG_DH, head);
    set8(REG_DL, 0x00);
    return call(BIOS_INT_DISK);
}
/* how many of the count sectors from lba do not hold value in every byte */
static u32 sectors_without(u32 lba, u8 count, u8 value) {
    u32 n = 0;
    for(u8 i=0; i<count; i++)
        if(!image_holds(lba + i, value)) n++;
    return n;
}
/* how many of the count sectors from lba no longer hold what insert_disk wrote */
static u32 sectors_changed(u32 lba, u8 count) {
    u32 n = 0;
    for(u8 i=0; i<count; i++)
        if(!image_untouched(lba + i)) n++;
    return n;
}
TEST_CASE(int13_05_fills_the_track_with_the_fill_byte) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    address_fields(3, 1, 18);
    set_flag(EFLAGS_CF, true);

    TEST_ASSERT(format_call(3, 1, 18));             // cylinder 3 head 1 starts at LBA 126

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 18);           // AL is left as the caller set it
    TEST_ASSERT_EQ_U32(sectors_without(126, 18, 0xF6), 0);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    TEST_ASSERT(at_caller());
    eject_disk();
}
TEST_CASE(int13_05_leaves_the_other_tracks) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    address_fields(3, 1, 18);
    format_call(3, 1, 18);

    // Expected: the tracks before and after are as they were
    TEST_ASSERT_EQ_U32(sectors_changed(108, 18), 0);
    TEST_ASSERT_EQ_U32(sectors_changed(144, 18), 0);
    eject_disk();
}
TEST_CASE(int13_05_reads_the_fill_byte_through_vector_1e) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    mem_write8(&m.mem, 0x0620 + 8, 0xE5);           // a table of the guest at 0000h 0620h
    mem_write16(&m.mem, 0x1E * 4, 0x0620);
    mem_write16(&m.mem, 0x1E * 4 + 2, 0x0000);
    address_fields(0, 0, 18);

    format_call(0, 0, 18);

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(sectors_without(0, 18, 0xE5), 0);
    eject_disk();
}
TEST_CASE(int13_05_accepts_the_fields_in_any_order) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    address_fields(0, 1, 18);
    for(u8 i=0; i<18; i++)
        mem_write8(&m.mem, 0x10200 + i * 4 + 2, 18 - i);    // sectors 18 down to 1
    format_call(0, 1, 18);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(sectors_without(18, 18, 0xF6), 0);
    eject_disk();
}
TEST_CASE(int13_05_rejects_a_field_off_the_track) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    u8 bad[5][2] = {{0, 4}, {1, 0}, {2, 0}, {2, 19}, {3, 0x03}};   // byte of the field, value

    u32 count_wrong = 0;
    for(u8 i=0; i<5; i++) {
        address_fields(3, 1, 18);
        mem_write8(&m.mem, 0x10200 + 17 * 4 + bad[i][0], bad[i][1]);    // spoil the last field
        format_call(3, 1, 18);
        if(!flag(EFLAGS_CF) || get8(REG_AH) != 0x04)
            count_wrong++;
    }

    // Expected: the fields are all checked before anything is written
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(sectors_changed(126, 18), 0);
    eject_disk();
}
TEST_CASE(int13_05_wants_the_whole_track) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    address_fields(3, 1, 19);

    format_call(3, 1, 9);                           // half a track
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    format_call(3, 1, 19);                          // one sector too many
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    format_call(3, 1, 0);                           // no fields at all
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    TEST_ASSERT_EQ_U32(sectors_changed(126, 18), 0);
    eject_disk();
}
TEST_CASE(int13_05_reports_errors) {
    // Initial values
    fresh_ready();
    address_fields(0, 0, 18);

    format_call(0, 0, 18);                          // no disk in the drive
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x80);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x80);

    insert_disk(SIZE_144M, false);
    address_fields(80, 0, 18);
    format_call(80, 0, 18);                         // cylinder past the last
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    address_fields(0, 2, 18);
    format_call(0, 2, 18);                          // no third head
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);

    // the buffer is four bytes a sector, 72 bytes from FFC0h run past the segment
    set8(REG_AH, 0x05);
    set8(REG_AL, 18);
    set8(REG_CH, 0);
    set8(REG_DH, 0);
    set8(REG_DL, 0x00);
    set16(REG_EBX, 0xFFC0);
    call(BIOS_INT_DISK);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x09);

    // a hard disk is not formatted here
    address_fields(0, 0, 18);
    set16(REG_EBX, 0x0200);
    set8(REG_AH, 0x05);
    set8(REG_DL, 0x80);
    call(BIOS_INT_DISK);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    TEST_ASSERT_EQ_U32(sectors_changed(1, 35), 0);  // sector 0 carries the boot signature bytes
    eject_disk();
}
TEST_CASE(int13_05_refuses_a_protected_disk) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    protect_disk();
    address_fields(0, 1, 18);

    TEST_ASSERT(format_call(0, 1, 18));             // cylinder 0 head 1 starts at LBA 18

    // Expected
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x03);         // write protected
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x03);
    TEST_ASSERT_EQ_U32(sectors_changed(18, 18), 0);
    TEST_ASSERT(at_caller());
    eject_disk();
}
TEST_CASE(int13_05_formats_a_720k_track) {
    fresh_ready();
    insert_disk(SIZE_720K, false);
    address_fields(1, 0, 9);
    format_call(1, 0, 9);                           // cylinder 1 head 0 starts at LBA 18

    // Expected: nine sectors, and the track after is as it was
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(sectors_without(18, 9, 0xF6), 0);
    TEST_ASSERT_EQ_U32(sectors_changed(27, 9), 0);
    address_fields(1, 0, 18);
    format_call(1, 0, 18);                          // not an 18 sector disk
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    eject_disk();
}
TEST_CASE(int13_17_accepts_a_720k_disk_in_a_144m_drive) {
    // Initial values
    fresh_ready();
    set_flag(EFLAGS_CF, true);
    set8(REG_AL, 0x04);
    TEST_ASSERT(disk_call(0x17, 0x00));

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);

    // the other codes belong to 5.25 inch drives
    u8 others[5] = {0x00, 0x01, 0x02, 0x03, 0x05};
    u32 count_wrong = 0;
    for(u8 i=0; i<5; i++) {
        set8(REG_AL, others[i]);
        disk_call(0x17, 0x00);
        if(!flag(EFLAGS_CF) || get8(REG_AH) != 0x01)
            count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT(at_caller());
}
TEST_CASE(int13_17_follows_the_cmos_drive_type) {
    fresh_ready();
    cmos_set_floppy_types(&m.cmos, 2, 0);           // drive A is 1.2 MB
    set8(REG_AL, 0x02);
    disk_call(0x17, 0x00);                          // 360K disk
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    set8(REG_AL, 0x03);
    disk_call(0x17, 0x00);                          // 1.2M disk
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    set8(REG_AL, 0x04);
    disk_call(0x17, 0x00);                          // no 3.5 inch disk fits
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
}
TEST_CASE(int13_17_fails_for_a_drive_that_is_not_fitted) {
    fresh_ready();
    set8(REG_AL, 0x04);
    disk_call(0x17, 0x01);                          // no drive B
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    set8(REG_AL, 0x04);
    disk_call(0x17, 0x80);                          // no hard disk
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
}
TEST_CASE(int13_18_accepts_the_geometry_of_the_image) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    segment_load_real_mode(&m.cpu, SEG_ES, 0x1234);
    set16(REG_EDI, 0x5678);
    set_flag(EFLAGS_CF, true);
    set8(REG_CH, 79);
    set8(REG_CL, 18);
    TEST_ASSERT(disk_call(0x18, 0x00));

    // Expected: ES and DI point at the parameter table in the ROM
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_ES].base, (u32) BIOS_ROM_SEGMENT << 4);
    TEST_ASSERT_EQ_U32(get16(REG_EDI), BIOS_DISKETTE_TABLE);
    TEST_ASSERT(at_caller());
    eject_disk();
}
TEST_CASE(int13_18_refuses_another_geometry) {
    // Initial values
    fresh_ready();
    insert_disk(SIZE_144M, false);
    segment_load_real_mode(&m.cpu, SEG_ES, 0x1234);
    set16(REG_EDI, 0x5678);
    u8 other[5][2] = {{79, 9}, {39, 9}, {79, 15}, {79, 36}, {79, 0x40 | 18}};  // CH, CL, the last is cylinder 335

    u32 count_wrong = 0;
    for(u8 i=0; i<5; i++) {
        set8(REG_CH, other[i][0]);
        set8(REG_CL, other[i][1]);
        disk_call(0x18, 0x00);
        if(!flag(EFLAGS_CF) || get8(REG_AH) != 0x0C)
            count_wrong++;
    }

    // Expected: ES and DI are only an answer on success
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_ES].base, 0x12340);
    TEST_ASSERT_EQ_U32(get16(REG_EDI), 0x5678);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x0C);
    eject_disk();
}
TEST_CASE(int13_18_follows_a_720k_image) {
    fresh_ready();
    insert_disk(SIZE_720K, false);
    set8(REG_CH, 79);
    set8(REG_CL, 9);
    disk_call(0x18, 0x00);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    set8(REG_CH, 79);
    set8(REG_CL, 18);
    disk_call(0x18, 0x00);                          // the drive could, this disk can not
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x0C);
    eject_disk();
}
TEST_CASE(int13_18_needs_a_disk_and_a_drive) {
    fresh_ready();
    set8(REG_CH, 79);
    set8(REG_CL, 18);
    disk_call(0x18, 0x00);                          // drive A is empty
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x80);
    set8(REG_CH, 79);
    set8(REG_CL, 18);
    disk_call(0x18, 0x01);                          // no drive B
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
}
/* ---------------------------------------------------------------- INT 13h, fixed disk */

#define HD_SMALL    65520u                          // 65 cylinders of 16 heads and 63 sectors
#define HD_WIDE     302400u                         // 300 cylinders, more than CH alone can count

/* give sector lba of the hard disk file the same pattern insert_disk uses */
static void hd_put(u32 lba) {
    u8 sector[512];
    for(u32 i=0; i<512; i++)
        sector[i] = pattern(lba, i);
    FILE *f = fopen(hd_path, "r+b");
    temp_seek(f, (u64) lba * 512);
    fwrite(sector, 1, 512, f);
    fclose(f);
}
/* true if sector lba of the hard disk file holds value in every byte */
static bool hd_holds(u32 lba, u8 value) {
    u8 sector[512];
    FILE *f = fopen(hd_path, "rb");
    temp_seek(f, (u64) lba * 512);
    size_t n = fread(sector, 1, 512, f);
    fclose(f);
    for(u32 i=0; i<512; i++)
        if(n != 512 || sector[i] != value) return false;
    return true;
}
/* INT 13h on drive 80h with a CHS address, count sectors and a buffer at ES:BX */
static bool hd_call(u8 ah, u16 cyl, u8 head, u8 sector, u8 count, u16 es, u16 bx) {
    segment_load_real_mode(&m.cpu, SEG_ES, es);
    set16(REG_EBX, bx);
    set8(REG_AH, ah);
    set8(REG_AL, count);
    set8(REG_CH, cyl & 0xFF);
    set8(REG_CL, (u8) (sector | ((cyl >> 8) << 6)));
    set8(REG_DH, head);
    set8(REG_DL, 0x80);
    return call(BIOS_INT_DISK);
}
TEST_CASE(int13_fixed_02_reads_by_chs) {
    // Initial values
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    hd_put(63);
    set_flag(EFLAGS_CF, true);

    TEST_ASSERT(hd_call(0x02, 0, 1, 1, 1, 0x1000, 0x0000));     // cylinder 0 head 1 sector 1 is LBA 63

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);
    TEST_ASSERT(memory_holds_sector(0x10000, 63));
    TEST_ASSERT(at_caller());
    eject_hard_disk();
}
TEST_CASE(int13_fixed_02_runs_over_heads_and_cylinders) {
    // Initial values
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    for(u32 lba = 61; lba <= 64; lba++)
        hd_put(lba);
    hd_put(1007);
    hd_put(1008);

    // Expected: sector 63 is followed by sector 1 of the next head
    hd_call(0x02, 0, 0, 62, 4, 0x1000, 0x0000);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 4);
    u32 count_wrong = 0;
    for(u8 i=0; i<4; i++)
        if(!memory_holds_sector(0x10000 + i * 512, 61 + i))
            count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);

    // and the last head by head 0 of the next cylinder
    hd_call(0x02, 0, 15, 63, 2, 0x2000, 0x0000);
    TEST_ASSERT(memory_holds_sector(0x20000, 1007));
    TEST_ASSERT(memory_holds_sector(0x20200, 1008));
    eject_hard_disk();
}
TEST_CASE(int13_fixed_02_takes_ten_bits_of_cylinder) {
    fresh_ready();
    insert_hard_disk(HD_WIDE);
    hd_put(0);
    hd_put(258048);                                 // cylinder 256 head 0 sector 1
    hd_call(0x02, 256, 0, 1, 1, 0x1000, 0x0000);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(memory_holds_sector(0x10000, 258048));  // not cylinder 0
    eject_hard_disk();
}
TEST_CASE(int13_fixed_02_moves_128_sectors_at_most) {
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    hd_put(127);
    hd_call(0x02, 0, 0, 1, 128, 0x1000, 0x0000);    // exactly one segment
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AL), 128);
    TEST_ASSERT(memory_holds_sector(0x10000 + 127 * 512, 127));
    hd_call(0x02, 0, 0, 1, 129, 0x1000, 0x0000);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_02_stops_at_the_end_of_the_disk) {
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    hd_put(HD_SMALL - 1);
    hd_call(0x02, 64, 15, 63, 2, 0x1000, 0x0000);   // the last sector and one more

    // Expected: what was read is reported
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);
    TEST_ASSERT(memory_holds_sector(0x10000, HD_SMALL - 1));
    eject_hard_disk();
}
TEST_CASE(int13_fixed_03_writes_to_the_image) {
    // Initial values
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    fill_memory(0x10200, 0xE5);
    set_flag(EFLAGS_CF, true);

    TEST_ASSERT(hd_call(0x03, 1, 2, 3, 1, 0x1000, 0x0200));     // LBA 1008 + 126 + 2

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);
    TEST_ASSERT(hd_holds(1136, 0xE5));
    TEST_ASSERT(hd_holds(1135, 0x00));
    TEST_ASSERT(hd_holds(1137, 0x00));
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_HD_STATUS), 0x00);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_03_refuses_a_protected_image) {
    // Initial values
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    m.hd.write_protected = true;                    // as an image that opens for reading only
    fill_memory(0x10000, 0xE5);

    hd_call(0x03, 0, 0, 2, 1, 0x1000, 0x0000);

    // Expected
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x03);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 0);            // no sector was moved
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_HD_STATUS), 0x03);
    TEST_ASSERT(hd_holds(1, 0x00));
    eject_hard_disk();
}
TEST_CASE(int13_fixed_04_verifies_without_moving_data) {
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    hd_put(0);
    fill_memory(0x10000, 0xE5);
    hd_call(0x04, 0, 0, 1, 3, 0x1000, 0x0000);

    // Expected: neither the memory nor the image changes
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AL), 3);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x10000), 0xE5);
    TEST_ASSERT(hd_holds(1, 0x00));
    hd_call(0x04, 64, 15, 63, 2, 0x1000, 0x0000);   // runs off the disk
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_transfer_reports_errors) {
    // Initial values
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    u16 bad[6][5] = {       // cylinder, head, sector, count, expected status
        {0, 0, 1, 0, 0x01},     // zero sectors
        {65, 0, 1, 1, 0x04},    // cylinder past the last
        {0, 16, 1, 1, 0x04},    // head past the last
        {0, 0, 0, 1, 0x04},     // sectors count from 1
        {0, 0, 64, 1, 0x04},    // sector past the track
        {256, 0, 1, 1, 0x04},   // cylinder bits in CL are not dropped
    };

    u32 count_wrong = 0;
    for(u8 i=0; i<6; i++) {
        hd_call(0x02, bad[i][0], (u8) bad[i][1], (u8) bad[i][2], (u8) bad[i][3], 0x1000, 0x0000);
        if(!flag(EFLAGS_CF) || get8(REG_AH) != bad[i][4] || get8(REG_AL) != 0)
            count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    hd_call(0x02, 0, 0, 1, 2, 0x1000, 0xFE00);      // the buffer passes the segment end
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x09);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_08_reports_the_last_chs) {
    // Initial values
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    segment_load_real_mode(&m.cpu, SEG_ES, 0x1234);
    set16(REG_EBX, 0x5678);
    set16(REG_EDI, 0x9ABC);
    set_flag(EFLAGS_CF, true);
    TEST_ASSERT(disk_call(0x08, 0x80));

    // Expected: the highest numbers, not the counts
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_CH), 64);
    TEST_ASSERT_EQ_U32(get8(REG_CL), 63);
    TEST_ASSERT_EQ_U32(get8(REG_DH), 15);
    TEST_ASSERT_EQ_U32(get8(REG_DL), 1);            // one fixed disk
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x5678);     // the drive type is a floppy answer
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_ES].base, 0x12340);
    TEST_ASSERT_EQ_U32(get16(REG_EDI), 0x9ABC);
    TEST_ASSERT(at_caller());
    eject_hard_disk();
}
TEST_CASE(int13_fixed_08_packs_the_high_cylinder_bits) {
    fresh_ready();
    insert_hard_disk(HD_WIDE);
    disk_call(0x08, 0x80);
    TEST_ASSERT_EQ_U32(get8(REG_CH), 0x2B);         // last cylinder 299 is 12Bh
    TEST_ASSERT_EQ_U32(get8(REG_CL), 0x40 | 63);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_15_reports_a_fixed_disk_and_size) {
    fresh_ready();
    insert_hard_disk(HD_WIDE);
    set_flag(EFLAGS_CF, true);
    TEST_ASSERT(disk_call(0x15, 0x80));

    // Expected: AH is the type, the sector count is in CX and DX
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x03);
    TEST_ASSERT_EQ_U32(((u32) get16(REG_ECX) << 16) | get16(REG_EDX), HD_WIDE);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_15_reports_no_drive) {
    fresh_ready();
    set_flag(EFLAGS_CF, true);
    disk_call(0x15, 0x80);                          // nothing attached
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    insert_hard_disk(HD_SMALL);
    disk_call(0x15, 0x81);                          // no second disk
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_housekeeping_calls_succeed) {
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    u8 functions[5] = {0x00, 0x0D, 0x10, 0x11, 0x14};   // reset, reset, ready, recalibrate, diagnostic

    u32 count_wrong = 0;
    for(u8 i=0; i<5; i++) {
        set_flag(EFLAGS_CF, true);
        disk_call(functions[i], 0x80);
        if(flag(EFLAGS_CF) || get8(REG_AH) != 0x00)
            count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT(at_caller());
    eject_hard_disk();
}
TEST_CASE(int13_fixed_0c_checks_the_cylinder_and_head) {
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    hd_call(0x0C, 64, 15, 1, 0, 0x0000, 0x0000);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    hd_call(0x0C, 65, 0, 1, 0, 0x0000, 0x0000);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    hd_call(0x0C, 0, 16, 1, 0, 0x0000, 0x0000);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_keeps_its_own_status_byte) {
    // Initial values
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    hd_call(0x02, 65, 0, 1, 1, 0x1000, 0x0000);     // fails with sector not found

    // Expected: the floppy status is not disturbed
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_HD_STATUS), 0x04);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    disk_call(0x01, 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    disk_call(0x01, 0x80);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_needs_the_drive_to_exist) {
    fresh_ready();
    hd_call(0x02, 0, 0, 1, 1, 0x1000, 0x0000);      // nothing attached
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    insert_hard_disk(HD_SMALL);
    disk_call(0x08, 0x81);                          // no second disk
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_unknown_function_fails) {
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    disk_call(0x41, 0x80);                          // no extensions
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    disk_call(0x05, 0x80);                          // no format of a fixed disk
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    eject_hard_disk();
}
TEST_CASE(int13_floppy_is_as_before_beside_a_hard_disk) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    insert_hard_disk(HD_SMALL);
    read_sectors(0, 0, 3, 1, 0x1000, 0x0000);       // floppy LBA 2
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(memory_holds_sector(0x10000, 2));
    disk_call(0x08, 0x00);
    TEST_ASSERT_EQ_U32(get8(REG_BL), 4);            // still the 1.44 MB drive
    TEST_ASSERT_EQ_U32(get8(REG_CL), 18);
    eject_hard_disk();
    eject_disk();
}
/* ---------------------------------------------------------------- boot order */

/* byte i of sector 0 of the hard disk made below, never what the floppy holds there */
static u8 hd_boot_byte(u32 i) {
    return (u8) ~pattern(0, i);
}
/* a hard disk whose sector 0 has code bytes and an empty partition table, a bootable one ends with 55h AAh */
static void insert_boot_hard_disk(bool bootable) {
    insert_hard_disk(HD_SMALL);
    hd_detach(&m.hd);                               // written while closed, so no stale buffer is read back
    u8 sector[512] = {0};
    for(u32 i=0; i<0x1BE; i++)
        sector[i] = hd_boot_byte(i);
    sector[510] = bootable ? 0x55 : 0x00;
    sector[511] = bootable ? 0xAA : 0x00;
    FILE *f = fopen(hd_path, "r+b");
    fwrite(sector, 1, 512, f);
    fclose(f);
    hd_attach(&m.hd, hd_path);
}
static void boot_order(u8 first, u8 second) {
    m.bios.boot_order[0] = first;
    m.bios.boot_order[1] = second;
}
/* as -boot does, the one drive boots or the machine stops */
static void boot_only(u8 drive) {
    m.bios.boot_order[0] = drive;
    m.bios.boot_order[1] = drive == 0x00 ? 0x80 : 0x00;
    m.bios.boot_fallback = false;
}
/* true if the CPU was handed to a boot sector at 0000h 7C00h */
static bool handed_over(void) {
    return !m.cpu.halted && m.cpu.seg[SEG_CS].selector == BIOS_BOOT_SEGMENT && m.cpu.eip == BIOS_BOOT_OFFSET &&
           mem_read16(&m.mem, 0x7DFE) == BIOS_BOOT_SIGNATURE;
}
TEST_CASE(boot_order_defaults_to_floppy_then_disk) {
    fresh();
    TEST_ASSERT_EQ_U32(m.bios.boot_order[0], 0x00);
    TEST_ASSERT_EQ_U32(m.bios.boot_order[1], 0x80);
}
TEST_CASE(post_boots_the_hard_disk_without_a_floppy) {
    // Initial values
    fresh();
    insert_boot_hard_disk(true);
    bios_post(&m.bios);

    // Expected: sector 0 of the disk is at 0000h 7C00h and DL names the disk
    TEST_ASSERT(handed_over());
    u32 count_wrong = 0;
    for(u32 i=0; i<0x1BE; i++)
        if(mem_read8(&m.mem, 0x7C00 + i) != hd_boot_byte(i))
            count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x80);
    TEST_ASSERT_EQ_U32(m.cpu.seg[SEG_SS].selector, 0x0000);
    TEST_ASSERT(get16(REG_ESP) != 0);
    TEST_ASSERT(flag(EFLAGS_IF));
    eject_hard_disk();
}
TEST_CASE(boot_read_leaves_the_status_bytes) {
    fresh();
    insert_boot_hard_disk(true);
    bios_post(&m.bios);
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_HD_STATUS), 0x00);       // the sector did not come through INT 13h
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_FLOPPY_STATUS), 0x00);
    eject_hard_disk();
}
TEST_CASE(post_prefers_the_floppy_by_default) {
    fresh();
    insert_disk(SIZE_144M, true);
    insert_boot_hard_disk(true);
    bios_post(&m.bios);
    TEST_ASSERT(handed_over());
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x00);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C00 + 100), pattern(0, 100));
    eject_hard_disk();
    eject_disk();
}
TEST_CASE(post_falls_back_from_an_unsigned_floppy) {
    fresh();
    insert_disk(SIZE_144M, false);
    insert_boot_hard_disk(true);
    bios_post(&m.bios);
    TEST_ASSERT(handed_over());
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x80);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C00 + 100), hd_boot_byte(100));
    eject_hard_disk();
    eject_disk();
}
TEST_CASE(post_boots_the_disk_first_when_ordered) {
    fresh();
    insert_disk(SIZE_144M, true);
    insert_boot_hard_disk(true);
    boot_order(0x80, 0x00);
    bios_post(&m.bios);
    TEST_ASSERT(handed_over());
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x80);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C00 + 100), hd_boot_byte(100));
    eject_hard_disk();
    eject_disk();
}
TEST_CASE(post_falls_back_from_a_blank_hard_disk) {
    fresh();
    insert_disk(SIZE_144M, true);
    insert_hard_disk(HD_SMALL);                     // all zeroes, as a new image is
    boot_order(0x80, 0x00);
    bios_post(&m.bios);
    TEST_ASSERT(handed_over());
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x00);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C00 + 100), pattern(0, 100));
    eject_hard_disk();
    eject_disk();
}
TEST_CASE(post_halts_when_neither_device_boots) {
    fresh();
    insert_disk(SIZE_144M, false);
    insert_boot_hard_disk(false);                   // code bytes but no signature
    boot_order(0x80, 0x00);
    bios_post(&m.bios);

    // Expected
    TEST_ASSERT(m.cpu.halted);
    TEST_ASSERT(screen_shows(0, 0, "No bootable device."));
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C01), 0x00);    // neither sector was copied
    eject_hard_disk();
    eject_disk();
}
TEST_CASE(post_halts_with_only_a_blank_hard_disk) {
    fresh();
    insert_hard_disk(HD_SMALL);
    boot_order(0x80, 0x00);
    bios_post(&m.bios);
    TEST_ASSERT(m.cpu.halted);
    TEST_ASSERT(screen_shows(0, 0, "No bootable device."));
    eject_hard_disk();
}
TEST_CASE(boot_skips_a_drive_number_that_does_not_exist) {
    fresh();
    insert_boot_hard_disk(true);
    boot_order(0x81, 0x80);                         // there is no second hard disk
    bios_post(&m.bios);
    TEST_ASSERT(handed_over());
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x80);
    eject_hard_disk();
}
TEST_CASE(boot_falls_back_by_default) {
    fresh();
    TEST_ASSERT(m.bios.boot_fallback);
}
TEST_CASE(boot_only_boots_the_floppy_it_names) {
    fresh();
    insert_disk(SIZE_144M, true);
    insert_boot_hard_disk(true);
    boot_only(0x00);
    bios_post(&m.bios);
    TEST_ASSERT(handed_over());
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x00);
    eject_hard_disk();
    eject_disk();
}
TEST_CASE(boot_only_boots_the_hard_disk_it_names) {
    fresh();
    insert_disk(SIZE_144M, true);
    insert_boot_hard_disk(true);
    boot_only(0x80);
    bios_post(&m.bios);
    TEST_ASSERT(handed_over());
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x80);
    eject_hard_disk();
    eject_disk();
}
TEST_CASE(boot_only_stops_without_a_floppy) {
    // Initial values
    fresh();
    insert_boot_hard_disk(true);                    // bootable, but not the drive that was asked for
    boot_only(0x00);
    bios_post(&m.bios);

    // Expected
    TEST_ASSERT(m.cpu.halted);
    TEST_ASSERT(screen_shows(0, 0, "Boot failed: there is no floppy in the drive."));
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C01), 0x00);    // the hard disk sector was not copied
    eject_hard_disk();
}
TEST_CASE(boot_only_stops_on_an_unsigned_floppy) {
    fresh();
    insert_disk(SIZE_144M, false);
    insert_boot_hard_disk(true);
    boot_only(0x00);
    bios_post(&m.bios);
    TEST_ASSERT(m.cpu.halted);
    TEST_ASSERT(screen_shows(0, 0, "Boot failed: the floppy is not bootable."));
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C01), 0x00);
    eject_hard_disk();
    eject_disk();
}
TEST_CASE(boot_only_stops_without_a_hard_disk) {
    fresh();
    insert_disk(SIZE_144M, true);                   // bootable, but not the drive that was asked for
    boot_only(0x80);
    bios_post(&m.bios);
    TEST_ASSERT(m.cpu.halted);
    TEST_ASSERT(screen_shows(0, 0, "Boot failed: there is no hard disk."));
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C01), 0x00);
    eject_disk();
}
TEST_CASE(boot_only_stops_on_a_blank_hard_disk) {
    fresh();
    insert_disk(SIZE_144M, true);
    insert_hard_disk(HD_SMALL);                     // all zeroes, as a new image is
    boot_only(0x80);
    bios_post(&m.bios);
    TEST_ASSERT(m.cpu.halted);
    TEST_ASSERT(screen_shows(0, 0, "Boot failed: the hard disk is not bootable."));
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C01), 0x00);
    eject_hard_disk();
    eject_disk();
}
TEST_CASE(int19_from_a_guest_boots_the_hard_disk) {
    fresh_ready();
    insert_boot_hard_disk(true);
    set8(REG_DL, 0x55);
    TEST_ASSERT(call(BIOS_INT_BOOTSTRAP));
    TEST_ASSERT(handed_over());                     // no IRET back to the caller
    TEST_ASSERT_EQ_U32(get8(REG_DL), 0x80);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x7C00 + 100), hd_boot_byte(100));
    eject_hard_disk();
}
/* ---------------------------------------------------------------- INT 13h extensions */

#define PACKET_AT   0x0600                          // where the cases keep their packet, DS is 0000h
#define HD_RAGGED   65536u                          // 65 cylinders and 16 sectors that CHS leaves out
#define HD_HUGE     20000000u                       // 9.5 GiB, past the 16450560 sectors CHS can reach

/* a disk address packet at DS and SI for count sectors at lba, the buffer at seg and off */
static void packet(u16 count, u16 seg, u16 off, u32 lba) {
    for(u8 i=0; i<16; i++)
        mem_write8(&m.mem, PACKET_AT + i, 0x00);
    mem_write8(&m.mem, PACKET_AT, 0x10);            // packet size
    mem_write16(&m.mem, PACKET_AT + 2, count);
    mem_write16(&m.mem, PACKET_AT + 4, off);
    mem_write16(&m.mem, PACKET_AT + 6, seg);
    mem_write16(&m.mem, PACKET_AT + 8, lba & 0xFFFF);
    mem_write16(&m.mem, PACKET_AT + 10, lba >> 16);
}
/* INT 13h function ah on drive 80h with DS and SI at the packet */
static bool ext_call(u8 ah) {
    set16(REG_ESI, PACKET_AT);
    return disk_call(ah, 0x80);
}
/* the sector count the BIOS left in the packet */
static u16 packet_count(void) {
    return mem_read16(&m.mem, PACKET_AT + 2);
}
/* a hard disk as drive 80h with the extensions switched on */
static void insert_lba_disk(u32 sectors) {
    insert_hard_disk(sectors);
    m.bios.int13_extensions = true;
}
TEST_CASE(int13_41_reports_extensions_when_enabled) {
    // Initial values
    fresh_ready();
    insert_lba_disk(HD_SMALL);
    set16(REG_EBX, 0x55AA);
    set16(REG_ECX, 0xFFFF);
    set_flag(EFLAGS_CF, true);
    TEST_ASSERT(disk_call(0x41, 0x80));

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0xAA55);     // the signature, swapped
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);         // version 1.x, not a status
    TEST_ASSERT_EQ_U32(get16(REG_ECX), 0x0001);     // extended disk access only
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_HD_STATUS), 0x00);
    TEST_ASSERT(at_caller());
    eject_hard_disk();
}
TEST_CASE(int13_41_wants_the_signature_in_bx) {
    fresh_ready();
    insert_lba_disk(HD_SMALL);
    set16(REG_EBX, 0x1234);
    disk_call(0x41, 0x80);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x1234);
    eject_hard_disk();
}
TEST_CASE(int13_extensions_are_off_unless_asked_for) {
    // Initial values
    fresh_ready();
    insert_hard_disk(HD_SMALL);
    hd_put(1000);
    fill_memory(0x20000, 0xE5);
    u8 functions[5] = {0x42, 0x43, 0x44, 0x47, 0x48};

    // Expected: the check fails, so a caller falls back to CHS
    set16(REG_EBX, 0x55AA);
    disk_call(0x41, 0x80);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x55AA);

    // and the functions behind it do nothing
    u32 count_wrong = 0;
    for(u8 i=0; i<5; i++) {
        packet(1, 0x2000, 0x0000, 1000);
        ext_call(functions[i]);
        if(!flag(EFLAGS_CF) || get8(REG_AH) != 0x01 || packet_count() != 1)
            count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x20000), 0xE5);
    TEST_ASSERT(hd_holds(1001, 0x00));
    eject_hard_disk();
}
TEST_CASE(int13_41_stays_absent_on_a_floppy) {
    fresh_ready();
    insert_disk(SIZE_144M, false);
    insert_lba_disk(HD_SMALL);
    set16(REG_EBX, 0x55AA);
    disk_call(0x41, 0x00);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x55AA);
    eject_hard_disk();
    eject_disk();
}
TEST_CASE(int13_41_needs_the_drive_to_exist) {
    fresh_ready();
    m.bios.int13_extensions = true;
    set16(REG_EBX, 0x55AA);
    disk_call(0x41, 0x80);                          // nothing attached
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get16(REG_EBX), 0x55AA);
}
TEST_CASE(int13_42_reads_by_lba) {
    // Initial values
    fresh_ready();
    insert_lba_disk(HD_SMALL);
    for(u32 lba = 1000; lba < 1004; lba++)
        hd_put(lba);
    packet(4, 0x2000, 0x0000, 1000);
    set_flag(EFLAGS_CF, true);

    TEST_ASSERT(ext_call(0x42));

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    u32 count_wrong = 0;
    for(u8 i=0; i<4; i++)
        if(!memory_holds_sector(0x20000 + i * 512, 1000 + i))
            count_wrong++;
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(packet_count(), 4);
    TEST_ASSERT(at_caller());
    eject_hard_disk();
}
TEST_CASE(int13_42_takes_the_packet_from_ds_and_si) {
    fresh_ready();
    insert_lba_disk(HD_SMALL);
    hd_put(77);                                     // not in the first sectors, attach left those in its buffer
    packet(1, 0x2000, 0x0000, 77);
    for(u8 i=0; i<16; i++)                          // the same packet again at 3000h 0040h
        mem_write8(&m.mem, 0x30040 + i, mem_read8(&m.mem, PACKET_AT + i));
    mem_write8(&m.mem, PACKET_AT, 0x00);            // and the first one spoiled
    segment_load_real_mode(&m.cpu, SEG_DS, 0x3000);
    set16(REG_ESI, 0x0040);
    disk_call(0x42, 0x80);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(memory_holds_sector(0x20000, 77));
    eject_hard_disk();
}
TEST_CASE(int13_42_reads_the_tail_chs_leaves_out) {
    // Initial values
    fresh_ready();
    insert_lba_disk(HD_RAGGED);
    hd_put(65519);
    hd_put(65530);

    // Expected: CHS ends with the last whole cylinder
    hd_call(0x02, 64, 15, 63, 2, 0x1000, 0x0000);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(get8(REG_AL), 1);
    TEST_ASSERT(memory_holds_sector(0x10000, 65519));

    // an LBA does not
    packet(1, 0x2000, 0x0000, 65530);
    ext_call(0x42);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(memory_holds_sector(0x20000, 65530));
    eject_hard_disk();
}
TEST_CASE(int13_42_reads_past_the_chs_limit) {
    fresh_ready();
    insert_lba_disk(HD_HUGE);
    hd_put(19000000);
    packet(1, 0x2000, 0x0000, 19000000);
    ext_call(0x42);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT(memory_holds_sector(0x20000, 19000000));

    // the CHS calls still describe 1024 cylinders of 255 heads
    disk_call(0x08, 0x80);
    TEST_ASSERT_EQ_U32(get8(REG_CH), 0xFF);
    TEST_ASSERT_EQ_U32(get8(REG_CL), 0xC0 | 63);
    TEST_ASSERT_EQ_U32(get8(REG_DH), 254);
    eject_hard_disk();
}
TEST_CASE(int13_42_stops_at_the_end_of_the_image) {
    fresh_ready();
    insert_lba_disk(HD_RAGGED);
    hd_put(HD_RAGGED - 1);
    packet(3, 0x2000, 0x0000, HD_RAGGED - 1);
    ext_call(0x42);

    // Expected: the packet says how many sectors were moved
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(packet_count(), 1);
    TEST_ASSERT(memory_holds_sector(0x20000, HD_RAGGED - 1));
    TEST_ASSERT_EQ_U32(bios_bda_read8(&m.bios, BDA_HD_STATUS), 0x04);
    eject_hard_disk();
}
TEST_CASE(int13_42_rejects_a_packet_it_cannot_use) {
    // Initial values
    fresh_ready();
    insert_lba_disk(HD_SMALL);
    fill_memory(0x20000, 0xE5);
    u16 bad[5][3] = {       // packet byte, value, expected status
        {0x00, 0x0F, 0x01},     // shorter than a packet
        {0x02, 0x00, 0x01},     // zero sectors
        {0x02, 0x80, 0x01},     // 128 sectors, one too many
        {0x0C, 0x01, 0x01},     // an LBA past 32 bits
        {0x05, 0xFE, 0x09},     // the buffer at FE00h passes the segment end with two sectors
    };

    u32 count_wrong = 0;
    for(u8 i=0; i<5; i++) {
        packet(2, 0x2000, 0x0000, 10);
        mem_write8(&m.mem, PACKET_AT + bad[i][0], (u8) bad[i][1]);
        ext_call(0x42);
        if(!flag(EFLAGS_CF) || get8(REG_AH) != bad[i][2])
            count_wrong++;
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x20000), 0xE5);       // nothing was read
    packet(1, 0x2000, 0x0000, HD_SMALL);            // one past the last sector
    ext_call(0x42);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(packet_count(), 0);
    eject_hard_disk();
}
TEST_CASE(int13_43_writes_by_lba) {
    // Initial values
    fresh_ready();
    insert_lba_disk(HD_SMALL);
    fill_memory(0x10200, 0xE5);
    fill_memory(0x10400, 0xE5);
    packet(2, 0x1000, 0x0200, 2000);
    set8(REG_AL, 0x00);                             // no verify

    TEST_ASSERT(ext_call(0x43));

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT(hd_holds(1999, 0x00));
    TEST_ASSERT(hd_holds(2000, 0xE5));
    TEST_ASSERT(hd_holds(2001, 0xE5));
    TEST_ASSERT(hd_holds(2002, 0x00));
    TEST_ASSERT_EQ_U32(packet_count(), 2);
    eject_hard_disk();
}
TEST_CASE(int13_43_refuses_a_protected_image) {
    fresh_ready();
    insert_lba_disk(HD_SMALL);
    m.hd.write_protected = true;
    fill_memory(0x10000, 0xE5);
    packet(1, 0x1000, 0x0000, 5);
    ext_call(0x43);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x03);
    TEST_ASSERT_EQ_U32(packet_count(), 0);          // no sector was moved
    TEST_ASSERT(hd_holds(5, 0x00));
    eject_hard_disk();
}
TEST_CASE(int13_44_verifies_by_lba_and_moves_nothing) {
    fresh_ready();
    insert_lba_disk(HD_RAGGED);
    fill_memory(0x20000, 0xE5);
    packet(3, 0x2000, 0x0000, 100);
    ext_call(0x44);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(packet_count(), 3);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, 0x20000), 0xE5);
    TEST_ASSERT(hd_holds(100, 0x00));
    packet(2, 0x2000, 0x0000, HD_RAGGED - 1);       // runs off the image
    ext_call(0x44);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    TEST_ASSERT_EQ_U32(packet_count(), 1);
    eject_hard_disk();
}
TEST_CASE(int13_47_seeks_inside_the_image) {
    fresh_ready();
    insert_lba_disk(HD_RAGGED);
    packet(0, 0x0000, 0x0000, HD_RAGGED - 1);
    ext_call(0x47);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    packet(0, 0x0000, 0x0000, HD_RAGGED);
    ext_call(0x47);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x04);
    eject_hard_disk();
}
TEST_CASE(int13_48_describes_the_whole_image) {
    // Initial values
    fresh_ready();
    insert_lba_disk(HD_RAGGED);
    for(u8 i=0; i<0x20; i++)
        mem_write8(&m.mem, PACKET_AT + i, 0xEE);
    mem_write16(&m.mem, PACKET_AT, 0x0042);         // the caller offers 66 bytes
    set_flag(EFLAGS_CF, true);

    TEST_ASSERT(ext_call(0x48));

    // Expected
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x00);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, PACKET_AT + 0x00), 0x001A);   // bytes filled in
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, PACKET_AT + 0x02), 0x0002);   // the CHS numbers are valid
    TEST_ASSERT_EQ_U32(mem_read32(&m.mem, PACKET_AT + 0x04), 65);
    TEST_ASSERT_EQ_U32(mem_read32(&m.mem, PACKET_AT + 0x08), 16);
    TEST_ASSERT_EQ_U32(mem_read32(&m.mem, PACKET_AT + 0x0C), 63);
    TEST_ASSERT_EQ_U32(mem_read32(&m.mem, PACKET_AT + 0x10), HD_RAGGED); // the file, tail included
    TEST_ASSERT_EQ_U32(mem_read32(&m.mem, PACKET_AT + 0x14), 0);
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, PACKET_AT + 0x18), 512);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, PACKET_AT + 0x1A), 0xEE);      // nothing past the answer
    eject_hard_disk();
}
TEST_CASE(int13_48_marks_chs_invalid_past_the_limit) {
    fresh_ready();
    insert_lba_disk(HD_HUGE);
    mem_write16(&m.mem, PACKET_AT, 0x001A);
    ext_call(0x48);
    TEST_ASSERT(!flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(mem_read16(&m.mem, PACKET_AT + 0x02), 0x0000);
    TEST_ASSERT_EQ_U32(mem_read32(&m.mem, PACKET_AT + 0x04), 1024);
    TEST_ASSERT_EQ_U32(mem_read32(&m.mem, PACKET_AT + 0x10), HD_HUGE);
    eject_hard_disk();
}
TEST_CASE(int13_48_wants_room_for_its_answer) {
    fresh_ready();
    insert_lba_disk(HD_SMALL);
    for(u8 i=0; i<0x20; i++)
        mem_write8(&m.mem, PACKET_AT + i, 0xEE);
    mem_write16(&m.mem, PACKET_AT, 0x0019);         // one byte short
    ext_call(0x48);
    TEST_ASSERT(flag(EFLAGS_CF));
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x01);
    TEST_ASSERT_EQ_U32(mem_read8(&m.mem, PACKET_AT + 2), 0xEE);
    eject_hard_disk();
}
TEST_CASE(int13_fixed_15_stays_at_the_chs_size) {
    fresh_ready();
    insert_lba_disk(HD_RAGGED);
    disk_call(0x15, 0x80);
    TEST_ASSERT_EQ_U32(get8(REG_AH), 0x03);
    TEST_ASSERT_EQ_U32(((u32) get16(REG_ECX) << 16) | get16(REG_EDX), 65520);  // the sectors a CHS call reaches
    eject_hard_disk();
}

TEST_MAIN_BEGIN("bios")
TEST_RUN(init_leaves_the_rest_of_the_machine_alone);
TEST_RUN(init_sizes_memory_from_the_machine);
TEST_RUN(init_builds_the_e820_map);
TEST_RUN(rom_has_reset_jump_and_id_bytes);
TEST_RUN(rom_stubs_are_entry_points);
TEST_RUN(post_builds_the_vector_table);
TEST_RUN(post_without_a_hard_disk_reports_none);
TEST_RUN(post_counts_the_hard_disk);
TEST_RUN(post_points_vector_41_at_the_disk_table);
TEST_RUN(post_fills_the_table_with_the_geometry);
TEST_RUN(post_table_follows_a_larger_disk);
TEST_RUN(post_leaves_the_diskette_table_beside_it);
TEST_RUN(post_fills_the_data_area);
TEST_RUN(post_programs_the_pic_and_pit);
TEST_RUN(post_without_a_disk_reports_and_halts);
TEST_RUN(post_boots_the_floppy);
TEST_RUN(post_refuses_a_disk_without_signature);
TEST_RUN(trap_returns_to_the_caller);
TEST_RUN(unhandled_vector_changes_nothing);
TEST_RUN(divide_error_reports_and_halts);
TEST_RUN(fault_stays_parked_when_trapped_again);
TEST_RUN(invalid_opcode_and_no_fpu_halt_too);
TEST_RUN(traps_and_bound_still_return);
TEST_RUN(irq5_in_service_is_masked_and_acknowledged);
TEST_RUN(unexpected_irq_masks_only_its_own_line);
TEST_RUN(vector_0d_without_irq5_is_a_fault);
TEST_RUN(vector_0c_without_irq4_is_a_fault);
TEST_RUN(spurious_irq_sends_no_eoi);
TEST_RUN(in_service_read_restores_the_request_register);
TEST_RUN(cascade_and_slave_vectors_reach_the_catch_all);
TEST_RUN(carry_and_zero_live_in_the_stacked_flags);
TEST_RUN(bda_helpers_address_0040_0000);
TEST_RUN(int11_returns_the_equipment_word);
TEST_RUN(int12_returns_conventional_memory);
TEST_RUN(int15_88_reports_extended_memory);
TEST_RUN(int15_e801_splits_at_16_mib);
TEST_RUN(int15_e820_walks_the_memory_map);
TEST_RUN(int15_e820_rejects_bad_requests);
TEST_RUN(int15_24xx_controls_the_a20_gate);
TEST_RUN(int15_wait_and_unknown_functions);
TEST_RUN(teletype_prints_and_advances);
TEST_RUN(teletype_control_codes_move_the_cursor);
TEST_RUN(teletype_scrolls_at_the_bottom);
TEST_RUN(int10_02_03_cursor_position_round_trip);
TEST_RUN(int10_01_sets_the_cursor_shape);
TEST_RUN(int10_09_writes_character_and_attribute);
TEST_RUN(int10_00_sets_mode_3_and_clears);
TEST_RUN(int10_06_al_0_clears_the_whole_window);
TEST_RUN(int10_06_moves_rows_up_and_blanks_the_bottom);
TEST_RUN(int10_06_leaves_cells_outside_the_window);
TEST_RUN(int10_07_moves_rows_down_and_blanks_the_top);
TEST_RUN(int10_07_leaves_cells_outside_the_window);
TEST_RUN(int10_07_full_screen_stays_on_the_page);
TEST_RUN(int10_06_07_count_of_the_height_or_more_clears);
TEST_RUN(int10_06_clamps_a_corner_past_the_screen);
TEST_RUN(int10_06_07_empty_window_changes_nothing);
TEST_RUN(int10_06_07_leave_cursor_and_registers);
TEST_RUN(int10_06_scrolls_the_active_page);
TEST_RUN(int10_06_does_nothing_in_a_graphics_mode);
TEST_RUN(int10_1104_reloads_the_font_over_guest_glyphs);
TEST_RUN(int10_1104_loads_the_block_in_bl);
TEST_RUN(int10_1104_uses_three_bits_of_bl);
TEST_RUN(int10_1104_leaves_registers_screen_and_bda);
TEST_RUN(rom_holds_the_font_beside_its_tables);
TEST_RUN(int10_1130_points_at_the_rom_font);
TEST_RUN(int10_1130_reports_the_bda_height_and_rows);
TEST_RUN(int10_1130_unknown_pointer_changes_nothing);
TEST_RUN(int10_11_unknown_subfunction_changes_nothing);
TEST_RUN(post_records_the_mode_control_byte);
TEST_RUN(int10_05_selects_the_page_and_start_address);
TEST_RUN(int10_05_brings_the_cursor_of_the_new_page);
TEST_RUN(int10_05_ignores_a_page_past_7);
TEST_RUN(int10_02_on_the_visible_page_adds_its_start);
TEST_RUN(teletype_follows_the_visible_page);
TEST_RUN(int10_00_goes_back_to_page_0);
TEST_RUN(int10_0a_writes_the_character_only);
TEST_RUN(int10_0a_writes_to_the_page_in_bh);
TEST_RUN(int10_13_writes_with_the_attribute_in_bl);
TEST_RUN(int10_13_obeys_control_codes);
TEST_RUN(int10_13_al_0_puts_the_cursor_back);
TEST_RUN(int10_13_reads_attribute_pairs);
TEST_RUN(int10_13_scrolls_past_the_last_row);
TEST_RUN(int10_13_rejects_a_bad_mode_or_position);
TEST_RUN(int10_13_skips_a_page_that_is_not_shown);
TEST_RUN(int10_1210_reports_a_colour_vga_with_256k);
TEST_RUN(int10_12_unknown_subfunction_changes_nothing);
TEST_RUN(int10_1a00_reports_a_colour_vga);
TEST_RUN(int10_1a01_is_accepted_and_stores_nothing);
TEST_RUN(int10_1a_unknown_subfunction_changes_nothing);
TEST_RUN(int10_1003_bl_0_gives_sixteen_backgrounds);
TEST_RUN(int10_1003_bl_1_turns_blink_back_on);
TEST_RUN(int10_1003_works_with_the_flip_flop_on_data);
TEST_RUN(int10_1010_sets_one_colour);
TEST_RUN(int10_1010_keeps_the_registers);
TEST_RUN(int10_1012_sets_a_block_of_colours);
TEST_RUN(int10_1012_sets_all_256_colours);
TEST_RUN(int10_1012_with_no_colours_writes_nothing);
TEST_RUN(int10_1012_stops_at_the_last_register);
TEST_RUN(int10_1012_keeps_the_registers);
TEST_RUN(int10_1015_reads_one_colour);
TEST_RUN(int10_1015_reads_back_what_1010_set);
TEST_RUN(int10_1017_reads_a_block_of_colours);
TEST_RUN(int10_1017_stops_at_the_last_register);
TEST_RUN(int10_1017_reads_back_what_1012_set);
TEST_RUN(int10_10_unknown_subfunction_changes_nothing);
TEST_RUN(kbd_buffer_holds_15_keys_in_order);
TEST_RUN(kbd_buffer_peek_leaves_the_key);
TEST_RUN(irq1_queues_scan_code_and_ascii);
TEST_RUN(irq1_tracks_shift_ctrl_and_caps_lock);
TEST_RUN(irq1_extended_prefix_covers_one_code);
TEST_RUN(int16_00_returns_the_oldest_key);
TEST_RUN(int16_00_waits_on_its_stub_for_irq1);
TEST_RUN(int16_01_reports_through_zf);
TEST_RUN(int16_02_returns_the_shift_flags);
TEST_RUN(post_reports_an_enhanced_keyboard);
TEST_RUN(irq1_alt_picks_the_alt_column);
TEST_RUN(irq1_ctrl_picks_the_ctrl_column);
TEST_RUN(irq1_alt_wins_over_ctrl_and_ctrl_over_shift);
TEST_RUN(irq1_shift_reaches_the_function_keys);
TEST_RUN(irq1_num_lock_inverts_shift_on_the_keypad);
TEST_RUN(irq1_grey_keys_queue_e0);
TEST_RUN(irq1_grey_keys_follow_ctrl_and_alt);
TEST_RUN(irq1_ignores_fake_shifts);
TEST_RUN(irq1_tracks_left_and_right_ctrl);
TEST_RUN(irq1_tracks_left_and_right_alt);
TEST_RUN(irq1_lock_keys_toggle_and_report_held);
TEST_RUN(irq1_insert_is_queued_without_a_state);
TEST_RUN(irq1_pause_does_not_toggle_num_lock);
TEST_RUN(irq1_drops_print_screen);
TEST_RUN(irq1_ignores_codes_past_the_table);
TEST_RUN(int16_00_hides_the_grey_keys);
TEST_RUN(int16_10_returns_them_raw);
TEST_RUN(int16_01_and_11_peek_the_same_way);
TEST_RUN(int16_05_stores_a_key);
TEST_RUN(int16_05_reports_a_full_buffer);
TEST_RUN(int16_12_returns_both_flag_bytes);
TEST_RUN(irq0_counts_ticks_and_acknowledges);
TEST_RUN(irq0_wraps_at_midnight);
TEST_RUN(irq0_runs_the_floppy_motor_timeout);
TEST_RUN(int_1b_and_1c_defaults_return_quietly);
TEST_RUN(resume_stubs_are_not_vectors);
TEST_RUN(vector_hooked_sees_a_changed_entry);
TEST_RUN(irq0_calls_a_hooked_int_1c_once_per_tick);
TEST_RUN(irq0_sends_eoi_after_the_hook_returns);
TEST_RUN(irq0_hook_may_chain_to_the_old_vector);
TEST_RUN(irq0_behind_a_hooked_int_08_ticks_once);
TEST_RUN(int15_4f_says_process_the_key);
TEST_RUN(irq1_asks_a_hooked_int_15_about_each_code);
TEST_RUN(irq1_hook_that_only_returns_keeps_the_key);
TEST_RUN(irq1_drops_a_key_the_hook_swallows);
TEST_RUN(irq1_uses_the_code_the_hook_returns);
TEST_RUN(irq1_hook_may_chain_to_the_bios);
TEST_RUN(irq1_ctrl_break_flags_and_empties_the_buffer);
TEST_RUN(irq1_ctrl_scroll_lock_is_a_break_too);
TEST_RUN(irq1_ctrl_break_calls_a_hooked_int_1b);
TEST_RUN(irq1_break_behind_a_hooked_int_15_nests_twice);
TEST_RUN(irq12_waits_for_a_whole_packet);
TEST_RUN(irq12_calls_the_handler_with_the_packet);
TEST_RUN(irq12_sends_eoi_after_the_handler_returns);
TEST_RUN(irq12_keeps_the_programs_registers);
TEST_RUN(irq12_without_a_handler_drops_the_packet);
TEST_RUN(irq12_drops_a_byte_that_cannot_start_a_packet);
TEST_RUN(irq12_with_nothing_waiting_only_acknowledges);
TEST_RUN(int15_c205_resets_the_mouse);
TEST_RUN(int15_c205_takes_three_byte_packets_only);
TEST_RUN(int15_c201_returns_the_self_test_and_the_id);
TEST_RUN(int15_c207_stores_the_handler);
TEST_RUN(int15_c207_null_pointer_removes_the_handler);
TEST_RUN(int15_c200_without_a_handler_is_refused);
TEST_RUN(int15_c200_enables_the_mouse);
TEST_RUN(int15_c200_opens_a_masked_cascade_line);
TEST_RUN(int15_c200_disables_the_mouse);
TEST_RUN(int15_c200_refuses_a_switch_above_one);
TEST_RUN(int15_c202_sets_the_sample_rate);
TEST_RUN(int15_c203_sets_the_resolution);
TEST_RUN(int15_c204_returns_the_device_id);
TEST_RUN(int15_c206_00_returns_the_mouse_state);
TEST_RUN(int15_c206_sets_the_scaling);
TEST_RUN(int15_c2_unknown_function_fails);
TEST_RUN(int15_c2_puts_the_command_byte_back);
TEST_RUN(int15_c2_works_with_the_mouse_port_closed);
TEST_RUN(int15_c2_drops_mouse_bytes_left_from_before);
TEST_RUN(int15_c2_leaves_a_waiting_key_alone);
TEST_RUN(int1a_00_reads_ticks_and_clears_midnight);
TEST_RUN(int1a_01_sets_the_tick_count);
TEST_RUN(int1a_02_reads_the_rtc);
TEST_RUN(int1a_04_reads_the_date);
TEST_RUN(int1a_02_04_ignore_update_in_progress);
TEST_RUN(int1a_03_sets_the_time);
TEST_RUN(int1a_03_selects_the_registers_in_order);
TEST_RUN(int1a_03_keeps_only_the_interrupt_enables);
TEST_RUN(int1a_05_sets_the_date);
TEST_RUN(int1a_05_selects_the_registers_in_order);
TEST_RUN(int13_00_01_reset_and_last_status);
TEST_RUN(int13_02_reads_one_sector);
TEST_RUN(int13_02_decodes_cylinder_head_sector);
TEST_RUN(int13_02_runs_across_heads_and_cylinders);
TEST_RUN(int13_02_reports_errors);
TEST_RUN(int13_08_reports_1440k_geometry);
TEST_RUN(int13_41_extensions_are_absent);
TEST_RUN(int13_15_reports_a_floppy_with_change_line);
TEST_RUN(int13_15_an_empty_drive_still_exists);
TEST_RUN(int13_15_reports_no_such_drive);
TEST_RUN(int13_15_follows_the_cmos_drive_types);
TEST_RUN(int13_15_leaves_success_as_the_last_status);
TEST_RUN(int13_16_reports_a_change_until_reset);
TEST_RUN(int13_16_an_empty_drive_reports_a_change);
TEST_RUN(int13_16_reports_a_missing_drive);
TEST_RUN(int13_16_reports_a_swap_after_reset);
TEST_RUN(int13_00_reset_clears_only_the_drive_in_dl);
TEST_RUN(irq6_marks_the_interrupt_and_acknowledges);
TEST_RUN(int19_from_a_guest_boots_without_returning);
TEST_RUN(int13_03_writes_one_sector);
TEST_RUN(int13_03_runs_across_heads_and_cylinders);
TEST_RUN(int13_03_then_02_reads_back_what_was_written);
TEST_RUN(int13_03_refuses_a_protected_disk);
TEST_RUN(int13_03_reports_errors);
TEST_RUN(int13_04_verifies_without_moving_data);
TEST_RUN(int13_04_reports_errors);
TEST_RUN(int13_05_fills_the_track_with_the_fill_byte);
TEST_RUN(int13_05_leaves_the_other_tracks);
TEST_RUN(int13_05_reads_the_fill_byte_through_vector_1e);
TEST_RUN(int13_05_accepts_the_fields_in_any_order);
TEST_RUN(int13_05_rejects_a_field_off_the_track);
TEST_RUN(int13_05_wants_the_whole_track);
TEST_RUN(int13_05_reports_errors);
TEST_RUN(int13_05_refuses_a_protected_disk);
TEST_RUN(int13_05_formats_a_720k_track);
TEST_RUN(int13_17_accepts_a_720k_disk_in_a_144m_drive);
TEST_RUN(int13_17_follows_the_cmos_drive_type);
TEST_RUN(int13_17_fails_for_a_drive_that_is_not_fitted);
TEST_RUN(int13_18_accepts_the_geometry_of_the_image);
TEST_RUN(int13_18_refuses_another_geometry);
TEST_RUN(int13_18_follows_a_720k_image);
TEST_RUN(int13_18_needs_a_disk_and_a_drive);
TEST_RUN(int13_fixed_02_reads_by_chs);
TEST_RUN(int13_fixed_02_runs_over_heads_and_cylinders);
TEST_RUN(int13_fixed_02_takes_ten_bits_of_cylinder);
TEST_RUN(int13_fixed_02_moves_128_sectors_at_most);
TEST_RUN(int13_fixed_02_stops_at_the_end_of_the_disk);
TEST_RUN(int13_fixed_03_writes_to_the_image);
TEST_RUN(int13_fixed_03_refuses_a_protected_image);
TEST_RUN(int13_fixed_04_verifies_without_moving_data);
TEST_RUN(int13_fixed_transfer_reports_errors);
TEST_RUN(int13_fixed_08_reports_the_last_chs);
TEST_RUN(int13_fixed_08_packs_the_high_cylinder_bits);
TEST_RUN(int13_fixed_15_reports_a_fixed_disk_and_size);
TEST_RUN(int13_fixed_15_reports_no_drive);
TEST_RUN(int13_fixed_housekeeping_calls_succeed);
TEST_RUN(int13_fixed_0c_checks_the_cylinder_and_head);
TEST_RUN(int13_fixed_keeps_its_own_status_byte);
TEST_RUN(int13_fixed_needs_the_drive_to_exist);
TEST_RUN(int13_fixed_unknown_function_fails);
TEST_RUN(int13_floppy_is_as_before_beside_a_hard_disk);
TEST_RUN(boot_order_defaults_to_floppy_then_disk);
TEST_RUN(post_boots_the_hard_disk_without_a_floppy);
TEST_RUN(boot_read_leaves_the_status_bytes);
TEST_RUN(post_prefers_the_floppy_by_default);
TEST_RUN(post_falls_back_from_an_unsigned_floppy);
TEST_RUN(post_boots_the_disk_first_when_ordered);
TEST_RUN(post_falls_back_from_a_blank_hard_disk);
TEST_RUN(post_halts_when_neither_device_boots);
TEST_RUN(post_halts_with_only_a_blank_hard_disk);
TEST_RUN(boot_skips_a_drive_number_that_does_not_exist);
TEST_RUN(boot_falls_back_by_default);
TEST_RUN(boot_only_boots_the_floppy_it_names);
TEST_RUN(boot_only_boots_the_hard_disk_it_names);
TEST_RUN(boot_only_stops_without_a_floppy);
TEST_RUN(boot_only_stops_on_an_unsigned_floppy);
TEST_RUN(boot_only_stops_without_a_hard_disk);
TEST_RUN(boot_only_stops_on_a_blank_hard_disk);
TEST_RUN(int19_from_a_guest_boots_the_hard_disk);
TEST_RUN(int13_41_reports_extensions_when_enabled);
TEST_RUN(int13_41_wants_the_signature_in_bx);
TEST_RUN(int13_extensions_are_off_unless_asked_for);
TEST_RUN(int13_41_stays_absent_on_a_floppy);
TEST_RUN(int13_41_needs_the_drive_to_exist);
TEST_RUN(int13_42_reads_by_lba);
TEST_RUN(int13_42_takes_the_packet_from_ds_and_si);
TEST_RUN(int13_42_reads_the_tail_chs_leaves_out);
TEST_RUN(int13_42_reads_past_the_chs_limit);
TEST_RUN(int13_42_stops_at_the_end_of_the_image);
TEST_RUN(int13_42_rejects_a_packet_it_cannot_use);
TEST_RUN(int13_43_writes_by_lba);
TEST_RUN(int13_43_refuses_a_protected_image);
TEST_RUN(int13_44_verifies_by_lba_and_moves_nothing);
TEST_RUN(int13_47_seeks_inside_the_image);
TEST_RUN(int13_48_describes_the_whole_image);
TEST_RUN(int13_48_marks_chs_invalid_past_the_limit);
TEST_RUN(int13_48_wants_room_for_its_answer);
TEST_RUN(int13_fixed_15_stays_at_the_chs_size);
if(m.mem.ram) mem_destroy(&m.mem);
TEST_MAIN_END()
