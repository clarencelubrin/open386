/********************************************* Segmentation Tests *********************************************
 * @file test_segment.c
 * @author Lubrin, Clarence, U.
 * @details Segmentation tests: descriptor format, gate format, limit checking incl. expand-down,
 *          type codes, real-mode loads.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/segment.h"
#include "cpu/memaccess.h"
#include "cpu_fixture.h"

/* parse a raw descriptor given as its high and low dword */
static SegmentDescriptor parse_descriptor(u32 hi, u32 lo) {
    DescriptorRaw raw;
    SegmentDescriptor desc;
    raw.hi = hi;
    raw.lo = lo;
    memset(&desc, 0, sizeof(desc));
    descriptor_parse(&raw, &desc);
    return desc;
}
/* parse a raw descriptor then pack it again, returns the packed high and low dword */
static DescriptorRaw repack_descriptor(u32 hi, u32 lo) {
    SegmentDescriptor desc = parse_descriptor(hi, lo);
    DescriptorRaw raw;
    raw.hi = ~hi;   // start from the wrong bits so pack has to write all of them
    raw.lo = ~lo;
    descriptor_pack(&desc, &raw);
    return raw;
}
/* parse a raw gate descriptor given as its high and low dword */
static GateDescriptor parse_gate(u32 hi, u32 lo) {
    DescriptorRaw raw;
    GateDescriptor gate;
    raw.hi = hi;
    raw.lo = lo;
    memset(&gate, 0, sizeof(gate));
    gate_parse(&raw, &gate);
    return gate;
}
/* present descriptor with DPL 0 that only has the S bit and the 4-bit type set */
static SegmentDescriptor descriptor_of_type(bool s, u8 type) {
    u32 access = DESC_ACCESS_P | (s ? DESC_ACCESS_S : 0) | type;
    return parse_descriptor(access << 8, 0x00000067);
}
/* write a raw descriptor into the entry of a descriptor table that selector points to */
static void write_table_entry(CPU *cpu, u32 table_base, u16 selector, u32 hi, u32 lo) {
    u32 entry_address = table_base + SEL_INDEX(selector) * 8;
    mem_write32(cpu->mem, entry_address,     lo);   // low dword first
    mem_write32(cpu->mem, entry_address+4,   hi);   // then high dword
}
/* point GDTR to the five entries of the GRUB Legacy GDT, the base is not a multiple of 8 */
static void load_grub_gdt(CPU *cpu) {
    cpu->gdtr.base = 0x8E84;
    cpu->gdtr.limit = 0x27;
    write_table_entry(cpu, cpu->gdtr.base, 0x00, 0x00000000, 0x00000000);   // null descriptor
    write_table_entry(cpu, cpu->gdtr.base, 0x08, 0x00CF9A00, 0x0000FFFF);   // 32-bit code
    write_table_entry(cpu, cpu->gdtr.base, 0x10, 0x00CF9200, 0x0000FFFF);   // 32-bit data
    write_table_entry(cpu, cpu->gdtr.base, 0x18, 0x00009E00, 0x0000FFFF);   // 16-bit code
    write_table_entry(cpu, cpu->gdtr.base, 0x20, 0x00009200, 0x0000FFFF);   // 16-bit data
}
/* arguments and results of descriptor_fetch */
typedef struct {
    u16 selector;
    u8 fault_vector;
    u32 fault_error_code;
    DescriptorRaw raw;
    u32 address;
} FetchArgs;
/* wrapper function for descriptor_fetch used for exception_wrapper func arg */
static void descriptor_fetch_wrapper(CPU *cpu, void *_args) {
    FetchArgs *args = (FetchArgs*) _args;
    args->address = descriptor_fetch(cpu, args->selector, &args->raw, args->fault_vector, args->fault_error_code);
}
/* arguments of cpu_check_segment_limit, the check runs on DS */
typedef struct {
    u32 offset;
    u8 size;
} LimitArgs;
/* wrapper function for cpu_check_segment_limit used for exception_wrapper func arg */
static void segment_limit_wrapper(CPU *cpu, void *_args) {
    LimitArgs *args = (LimitArgs*) _args;
    cpu_check_segment_limit(cpu, &cpu->seg[SEG_DS], SEG_DS, args->offset, args->size, ACCESS_READ);
}
/* true when an access of size bytes at offset is inside the limit of DS */
static bool offset_in_limit(u32 offset, u8 size) {
    LimitArgs args = {.offset=offset, .size=size};
    RaisedException exc = exception_wrapper(segment_limit_wrapper, (void *) &args);
    return !exc.raised;
}
/* arguments of segment_load */
typedef struct {
    u8 reg;
    u16 selector;
} LoadArgs;
/* wrapper function for segment_load used for exception_wrapper func arg */
static void segment_load_wrapper(CPU *cpu, void *_args) {
    LoadArgs *args = (LoadArgs*) _args;
    segment_load(cpu, args->reg, args->selector);
}
/* enter protected mode at CPL=0 with a GDT that holds LDT descriptors and entries that are not an LDT */
static void load_ldt_gdt(CPU *cpu) {
    cpu->gdtr.base = 0x8E84;
    cpu->gdtr.limit = 0x4F;
    write_table_entry(cpu, cpu->gdtr.base, 0x00, 0x00000000, 0x00000000);   // null descriptor
    write_table_entry(cpu, cpu->gdtr.base, 0x08, 0x00CF9A00, 0x0000FFFF);   // 32-bit code
    write_table_entry(cpu, cpu->gdtr.base, 0x10, 0x00CF9200, 0x0000FFFF);   // 32-bit data, type=2 with S=1
    write_table_entry(cpu, cpu->gdtr.base, 0x18, 0x00009E00, 0x0000FFFF);   // 16-bit code
    write_table_entry(cpu, cpu->gdtr.base, 0x20, 0x00009200, 0x0000FFFF);   // 16-bit data
    write_table_entry(cpu, cpu->gdtr.base, 0x28, 0x00008200, 0x50000067);   // LDT, base=0x5000, limit=0x67
    write_table_entry(cpu, cpu->gdtr.base, 0x30, 0x00000200, 0x60000067);   // LDT, not present
    write_table_entry(cpu, cpu->gdtr.base, 0x38, 0x00008900, 0x70000067);   // 32-bit TSS
    write_table_entry(cpu, cpu->gdtr.base, 0x40, 0x00008C00, 0x00080000);   // 32-bit call gate
    write_table_entry(cpu, cpu->gdtr.base, 0x48, 0x00808212, 0x30000001);   // LDT, base=0x123000, G=1
    cpu_set_mode(cpu, CPU_MODE_PROTECTED);
    cpu_set_cpl(cpu, 0);
}
/* give LDTR a known table so a failed load can be told from a load that wrote something */
static void set_ldtr(CPU *cpu, u16 selector, u32 base, u32 limit) {
    cpu->ldtr.selector = selector;
    cpu->ldtr.base = base;
    cpu->ldtr.limit = limit;
    cpu->ldtr.valid = true;
}
/* wrapper function for ldtr_load used for exception_wrapper func arg */
static void ldtr_load_wrapper(CPU *cpu, void *_args) {
    u16 *selector = (u16*) _args;
    ldtr_load(cpu, *selector);
}
/* enter protected mode at CPL=0 with a GDT that holds TSS descriptors and entries that are not a TSS */
static void load_tss_gdt(CPU *cpu) {
    cpu->gdtr.base = 0x8E84;
    cpu->gdtr.limit = 0x5F;
    write_table_entry(cpu, cpu->gdtr.base, 0x00, 0x00000000, 0x00000000);   // null descriptor
    write_table_entry(cpu, cpu->gdtr.base, 0x08, 0x00CF9A00, 0x0000FFFF);   // 32-bit code
    write_table_entry(cpu, cpu->gdtr.base, 0x10, 0x00CF9200, 0x0000FFFF);   // 32-bit data
    write_table_entry(cpu, cpu->gdtr.base, 0x18, 0x00CF9100, 0x0000FFFF);   // read-only data, type=1 with S=1
    write_table_entry(cpu, cpu->gdtr.base, 0x20, 0x00008200, 0x50000067);   // LDT
    write_table_entry(cpu, cpu->gdtr.base, 0x28, 0x00008900, 0x70000067);   // 32-bit TSS, base=0x7000, limit=0x67
    write_table_entry(cpu, cpu->gdtr.base, 0x30, 0x00008100, 0x7800002B);   // 16-bit TSS, base=0x7800, limit=0x2B
    write_table_entry(cpu, cpu->gdtr.base, 0x38, 0x00008B00, 0x72000067);   // 32-bit TSS, busy
    write_table_entry(cpu, cpu->gdtr.base, 0x40, 0x00000900, 0x74000067);   // 32-bit TSS, not present
    write_table_entry(cpu, cpu->gdtr.base, 0x48, 0x00008C00, 0x00080000);   // 32-bit call gate
    write_table_entry(cpu, cpu->gdtr.base, 0x50, 0x0080E912, 0x30000001);   // 32-bit TSS, DPL=3, base=0x123000, G=1
    write_table_entry(cpu, cpu->gdtr.base, 0x58, 0x00008300, 0x7A00002B);   // 16-bit TSS, busy
    cpu_set_mode(cpu, CPU_MODE_PROTECTED);
    cpu_set_cpl(cpu, 0);
}
/* give TR a known TSS so a failed load can be told from a load that wrote something */
static void set_tr(CPU *cpu, u16 selector, u32 base, u32 limit) {
    cpu->tr.selector = selector;
    cpu->tr.base = base;
    cpu->tr.limit = limit;
    cpu->tr.valid = true;
}
/* wrapper function for tr_load used for exception_wrapper func arg */
static void tr_load_wrapper(CPU *cpu, void *_args) {
    u16 *selector = (u16*) _args;
    tr_load(cpu, *selector);
}
/* put a loaded code or data segment in the cache of one segment register */
static void set_cached_segment(CPU *cpu, u8 reg, u16 selector, u8 type, u8 dpl) {
    cpu->seg[reg].selector = selector;
    cpu->seg[reg].base = 0;
    cpu->seg[reg].limit = 0xFFFF;
    cpu->seg[reg].type = type;
    cpu->seg[reg].s = true;
    cpu->seg[reg].dpl = dpl;
    cpu->seg[reg].present = true;
    cpu->seg[reg].valid = true;
}
/* arguments of cpu_check_access */
typedef struct {
    u8 seg;
    u32 offset;
    u8 size;
    u8 access;
} SegAccessArgs;
/* wrapper function for cpu_check_access used for exception_wrapper func arg */
static void segment_access_wrapper(CPU *cpu, void *_args) {
    SegAccessArgs *args = (SegAccessArgs*) _args;
    cpu_check_access(cpu, args->seg, args->offset, args->size, args->access);
}
TEST_CASE(descriptor_parse_base_fragments_and_limit_granularity) {
    // hi: base 31..24 = 0x9A, flags = 0101, limit 19..16 = 0x3, access = 0xB2, base 23..16 = 0xBC
    // lo: base 15..0 = 0x5678, limit 15..0 = 0x1234
    SegmentDescriptor desc = parse_descriptor(0x9A53B2BC, 0x56781234);

    // Expected
    TEST_ASSERT_EQ_U32(desc.base, 0x9ABC5678);      // base=0x9ABC5678, every fragment has its own value
    TEST_ASSERT_EQ_U32(desc.limit_raw, 0x31234);    // limit_raw=0x31234
    TEST_ASSERT_EQ_U32(desc.limit, 0x31234);        // G=0, limit stays in bytes
    TEST_ASSERT(!desc.granularity);

    // Same descriptor with G=1
    desc = parse_descriptor(0x9AD3B2BC, 0x56781234);

    // Expected
    TEST_ASSERT_EQ_U32(desc.base, 0x9ABC5678);      // base unchanged
    TEST_ASSERT_EQ_U32(desc.limit_raw, 0x31234);    // raw field is kept
    TEST_ASSERT_EQ_U32(desc.limit, 0x31234FFF);     // 4 KB units, low 12 bits all ones
    TEST_ASSERT(desc.granularity);

    // Limit boundaries
    TEST_ASSERT_EQ_U32(parse_descriptor(0x00009200, 0x00000000).limit, 0x00000000);     // G=0, raw=0
    TEST_ASSERT_EQ_U32(parse_descriptor(0x000F9200, 0x0000FFFF).limit, 0x000FFFFF);     // G=0, raw=0xFFFFF
    TEST_ASSERT_EQ_U32(parse_descriptor(0x00809200, 0x00000000).limit, 0x00000FFF);     // G=1, raw=0
    TEST_ASSERT_EQ_U32(parse_descriptor(0x008F9200, 0x0000FFFF).limit, 0xFFFFFFFF);     // G=1, raw=0xFFFFF
}
TEST_CASE(descriptor_parse_access_and_flag_bits) {
    // access = 0xB2: P=1, DPL=1, S=1, type=2
    // flags  = 0101: G=0, D/B=1, reserved=0, AVL=1
    SegmentDescriptor desc = parse_descriptor(0x9A53B2BC, 0x56781234);

    // Expected
    TEST_ASSERT_EQ_U32(desc.type, 0x2);
    TEST_ASSERT_EQ_U32(desc.dpl, 1);
    TEST_ASSERT(desc.s);
    TEST_ASSERT(desc.present);
    TEST_ASSERT(desc.avl);
    TEST_ASSERT(desc.db);
    TEST_ASSERT(!desc.granularity);
    TEST_ASSERT(!desc.reserved_set);

    // The opposite pattern
    // access = 0x5A: P=0, DPL=2, S=1, type=0xA
    // flags  = 1000: G=1, D/B=0, reserved=0, AVL=0
    desc = parse_descriptor(0x128F5A34, 0xABCDFFFE);

    // Expected
    TEST_ASSERT_EQ_U32(desc.base, 0x1234ABCD);
    TEST_ASSERT_EQ_U32(desc.limit_raw, 0xFFFFE);
    TEST_ASSERT_EQ_U32(desc.limit, 0xFFFFEFFF);
    TEST_ASSERT_EQ_U32(desc.type, 0xA);
    TEST_ASSERT_EQ_U32(desc.dpl, 2);
    TEST_ASSERT(desc.s);
    TEST_ASSERT(!desc.present);
    TEST_ASSERT(!desc.avl);
    TEST_ASSERT(!desc.db);
    TEST_ASSERT(desc.granularity);
    TEST_ASSERT(!desc.reserved_set);
}
TEST_CASE(descriptor_parse_expand_down_same_as_expand_up) {
    // Expand-down data segment (type=6), flat 4 GB
    SegmentDescriptor desc = parse_descriptor(0x00CF9600, 0x0000FFFF);

    // The parser does not treat it differently, the limit check does that later
    TEST_ASSERT_EQ_U32(desc.type, 0x6);
    TEST_ASSERT_EQ_U32(desc.limit_raw, 0xFFFFF);
    TEST_ASSERT_EQ_U32(desc.limit, 0xFFFFFFFF);
}
TEST_CASE(descriptor_parse_grub_gdt_entries) {
    // The four descriptors of the GRUB Legacy GDT, taken from the ICS-OS floppy image
    SegmentDescriptor desc;

    // 0x08: 32-bit code, flat 4 GB
    desc = parse_descriptor(0x00CF9A00, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(desc.base, 0);
    TEST_ASSERT_EQ_U32(desc.limit, 0xFFFFFFFF);
    TEST_ASSERT_EQ_U32(desc.type, 0xA);
    TEST_ASSERT(desc.db);

    // 0x10: 32-bit data, flat 4 GB
    desc = parse_descriptor(0x00CF9200, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(desc.base, 0);
    TEST_ASSERT_EQ_U32(desc.limit, 0xFFFFFFFF);
    TEST_ASSERT_EQ_U32(desc.type, 0x2);
    TEST_ASSERT(desc.db);

    // 0x18: 16-bit code, 64 KB
    desc = parse_descriptor(0x00009E00, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(desc.base, 0);
    TEST_ASSERT_EQ_U32(desc.limit, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(desc.type, 0xE);
    TEST_ASSERT(!desc.db);

    // 0x20: 16-bit data, 64 KB
    desc = parse_descriptor(0x00009200, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(desc.base, 0);
    TEST_ASSERT_EQ_U32(desc.limit, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(desc.type, 0x2);
    TEST_ASSERT(!desc.db);
}
TEST_CASE(descriptor_parse_writes_every_field) {
    DescriptorRaw raw;
    SegmentDescriptor desc;

    // Fill every field with ones, then parse the null descriptor
    desc.base = 0xFFFFFFFF;
    desc.limit_raw = 0xFFFFFFFF;
    desc.limit = 0xFFFFFFFF;
    desc.type = 0xFF;
    desc.dpl = 0xFF;
    desc.s = true;
    desc.present = true;
    desc.avl = true;
    desc.db = true;
    desc.granularity = true;
    desc.reserved_set = true;
    raw.hi = 0x00000000;
    raw.lo = 0x00000000;
    descriptor_parse(&raw, &desc);

    // Expected: nothing is left of the ones
    TEST_ASSERT_EQ_U32(desc.base, 0);
    TEST_ASSERT_EQ_U32(desc.limit_raw, 0);
    TEST_ASSERT_EQ_U32(desc.limit, 0);
    TEST_ASSERT_EQ_U32(desc.type, 0);
    TEST_ASSERT_EQ_U32(desc.dpl, 0);
    TEST_ASSERT(!desc.s);
    TEST_ASSERT(!desc.present);
    TEST_ASSERT(!desc.avl);
    TEST_ASSERT(!desc.db);
    TEST_ASSERT(!desc.granularity);
    TEST_ASSERT(!desc.reserved_set);

    // Fill every field with zeros, then parse a descriptor of all ones
    desc = parse_descriptor(0xFFFFFFFF, 0xFFFFFFFF);

    // Expected: every field is at its largest value
    TEST_ASSERT_EQ_U32(desc.base, 0xFFFFFFFF);
    TEST_ASSERT_EQ_U32(desc.limit_raw, 0xFFFFF);
    TEST_ASSERT_EQ_U32(desc.limit, 0xFFFFFFFF);
    TEST_ASSERT_EQ_U32(desc.type, 0xF);
    TEST_ASSERT_EQ_U32(desc.dpl, 3);
    TEST_ASSERT(desc.s);
    TEST_ASSERT(desc.present);
    TEST_ASSERT(desc.avl);
    TEST_ASSERT(desc.db);
    TEST_ASSERT(desc.granularity);
    TEST_ASSERT(desc.reserved_set);
}
TEST_CASE(descriptor_pack_is_inverse_of_parse) {
    DescriptorRaw raw;

    // Data segment with G=0
    raw = repack_descriptor(0x9A53B2BC, 0x56781234);
    TEST_ASSERT_EQ_U32(raw.hi, 0x9A53B2BC);
    TEST_ASSERT_EQ_U32(raw.lo, 0x56781234);

    // Same with G=1
    raw = repack_descriptor(0x9AD3B2BC, 0x56781234);
    TEST_ASSERT_EQ_U32(raw.hi, 0x9AD3B2BC);
    TEST_ASSERT_EQ_U32(raw.lo, 0x56781234);

    // Not-present code segment with DPL=2
    raw = repack_descriptor(0x128F5A34, 0xABCDFFFE);
    TEST_ASSERT_EQ_U32(raw.hi, 0x128F5A34);
    TEST_ASSERT_EQ_U32(raw.lo, 0xABCDFFFE);

    // GRUB 32-bit code segment
    raw = repack_descriptor(0x00CF9A00, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(raw.hi, 0x00CF9A00);
    TEST_ASSERT_EQ_U32(raw.lo, 0x0000FFFF);

    // System descriptor: 32-bit TSS with limit=0x67
    raw = repack_descriptor(0x00008900, 0x00000067);
    TEST_ASSERT_EQ_U32(raw.hi, 0x00008900);
    TEST_ASSERT_EQ_U32(raw.lo, 0x00000067);

    // Null descriptor
    raw = repack_descriptor(0x00000000, 0x00000000);
    TEST_ASSERT_EQ_U32(raw.hi, 0x00000000);
    TEST_ASSERT_EQ_U32(raw.lo, 0x00000000);
}
TEST_CASE(descriptor_pack_uses_limit_raw) {
    DescriptorRaw raw;
    SegmentDescriptor desc;

    // Initial values: G=1, so limit and limit_raw are different
    memset(&desc, 0, sizeof(desc));
    desc.base = 0x00ABCDEF;
    desc.limit_raw = 0x12345;
    desc.limit = 0x12345FFF;
    desc.type = 0x3;
    desc.dpl = 3;
    desc.s = true;
    desc.present = true;
    desc.db = true;
    desc.granularity = true;

    raw.hi = 0;
    raw.lo = 0;
    descriptor_pack(&desc, &raw);

    // Expected: the 20-bit field comes from limit_raw, not from the expanded limit
    TEST_ASSERT_EQ_U32(raw.lo, 0xCDEF2345);     // base 15..0 | limit 15..0
    TEST_ASSERT_EQ_U32(raw.hi, 0x00C1F3AB);     // base 31..24 | flags, limit 19..16 | access | base 23..16
}
TEST_CASE(descriptor_reserved_bit21_rejected) {
    // The parser only records bit 21 in reserved_set
    // What a segment load does with it is decided where descriptors are loaded
    SegmentDescriptor desc;
    DescriptorRaw raw;

    // flags = 0010: only bit 21
    desc = parse_descriptor(0x00209200, 0x0000FFFF);
    TEST_ASSERT(desc.reserved_set);
    TEST_ASSERT(!desc.avl);                         // bit 20 next to it stays clear
    TEST_ASSERT(!desc.db);                          // bit 22 next to it stays clear
    TEST_ASSERT(!desc.granularity);
    TEST_ASSERT_EQ_U32(desc.limit_raw, 0x0FFFF);    // not part of limit 19..16
    TEST_ASSERT_EQ_U32(desc.limit, 0x0FFFF);

    // flags = 1101: everything except bit 21
    desc = parse_descriptor(0x00D09200, 0x0000FFFF);
    TEST_ASSERT(!desc.reserved_set);
    TEST_ASSERT(desc.avl);
    TEST_ASSERT(desc.db);
    TEST_ASSERT(desc.granularity);

    // flags = 1111 with a full limit
    desc = parse_descriptor(0x00FF9200, 0x0000FFFF);
    TEST_ASSERT(desc.reserved_set);
    TEST_ASSERT_EQ_U32(desc.limit_raw, 0xFFFFF);
    TEST_ASSERT_EQ_U32(desc.limit, 0xFFFFFFFF);

    // The bit survives parse then pack
    raw = repack_descriptor(0x00209200, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(raw.hi, 0x00209200);
    TEST_ASSERT_EQ_U32(raw.lo, 0x0000FFFF);
    raw = repack_descriptor(0x00EF9200, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(raw.hi, 0x00EF9200);
    TEST_ASSERT_EQ_U32(raw.lo, 0x0000FFFF);
}
TEST_CASE(system_type_codes_match_table_3_2) {
    // One system descriptor (S=0) for every type code
    SegmentDescriptor sys[16];
    for(u8 type=0; type<16; type++)
        sys[type] = descriptor_of_type(false, type);

    // Type codes
    TEST_ASSERT_EQ_U32(DESC_SYS_TSS16_AVAIL, 0x1);
    TEST_ASSERT_EQ_U32(DESC_SYS_LDT,         0x2);
    TEST_ASSERT_EQ_U32(DESC_SYS_TSS16_BUSY,  0x3);
    TEST_ASSERT_EQ_U32(DESC_SYS_CALLGATE16,  0x4);
    TEST_ASSERT_EQ_U32(DESC_SYS_TASKGATE,    0x5);
    TEST_ASSERT_EQ_U32(DESC_SYS_INTGATE16,   0x6);
    TEST_ASSERT_EQ_U32(DESC_SYS_TRAPGATE16,  0x7);
    TEST_ASSERT_EQ_U32(DESC_SYS_TSS32_AVAIL, 0x9);
    TEST_ASSERT_EQ_U32(DESC_SYS_TSS32_BUSY,  0xB);
    TEST_ASSERT_EQ_U32(DESC_SYS_CALLGATE32,  0xC);
    TEST_ASSERT_EQ_U32(DESC_SYS_INTGATE32,   0xE);
    TEST_ASSERT_EQ_U32(DESC_SYS_TRAPGATE32,  0xF);

    // TSS: 16-bit and 32-bit, available and busy
    TEST_ASSERT(desc_is_tss(&sys[DESC_SYS_TSS16_AVAIL]));
    TEST_ASSERT(desc_is_tss(&sys[DESC_SYS_TSS16_BUSY]));
    TEST_ASSERT(desc_is_tss(&sys[DESC_SYS_TSS32_AVAIL]));
    TEST_ASSERT(desc_is_tss(&sys[DESC_SYS_TSS32_BUSY]));
    // Not a TSS: LDT, gates and reserved
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_RESERVED0]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_LDT]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_CALLGATE16]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_TASKGATE]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_INTGATE16]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_TRAPGATE16]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_RESERVED8]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_RESERVED10]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_CALLGATE32]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_RESERVED13]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_INTGATE32]));
    TEST_ASSERT(!desc_is_tss(&sys[DESC_SYS_TRAPGATE32]));

    // Gates: call, task, interrupt and trap
    TEST_ASSERT(desc_is_gate(&sys[DESC_SYS_CALLGATE16]));
    TEST_ASSERT(desc_is_gate(&sys[DESC_SYS_TASKGATE]));
    TEST_ASSERT(desc_is_gate(&sys[DESC_SYS_INTGATE16]));
    TEST_ASSERT(desc_is_gate(&sys[DESC_SYS_TRAPGATE16]));
    TEST_ASSERT(desc_is_gate(&sys[DESC_SYS_CALLGATE32]));
    TEST_ASSERT(desc_is_gate(&sys[DESC_SYS_INTGATE32]));
    TEST_ASSERT(desc_is_gate(&sys[DESC_SYS_TRAPGATE32]));
    // Not a gate: LDT, TSS and reserved
    TEST_ASSERT(!desc_is_gate(&sys[DESC_SYS_RESERVED0]));
    TEST_ASSERT(!desc_is_gate(&sys[DESC_SYS_TSS16_AVAIL]));
    TEST_ASSERT(!desc_is_gate(&sys[DESC_SYS_LDT]));
    TEST_ASSERT(!desc_is_gate(&sys[DESC_SYS_TSS16_BUSY]));
    TEST_ASSERT(!desc_is_gate(&sys[DESC_SYS_RESERVED8]));
    TEST_ASSERT(!desc_is_gate(&sys[DESC_SYS_TSS32_AVAIL]));
    TEST_ASSERT(!desc_is_gate(&sys[DESC_SYS_RESERVED10]));
    TEST_ASSERT(!desc_is_gate(&sys[DESC_SYS_TSS32_BUSY]));
    TEST_ASSERT(!desc_is_gate(&sys[DESC_SYS_RESERVED13]));
}
TEST_CASE(system_descriptor_is_never_code_or_data) {
    u32 count_wrong = 0;
    for(u8 type=0; type<16; type++) {
        SegmentDescriptor sys = descriptor_of_type(false, type);
        if(!desc_is_system(&sys))           count_wrong++;
        if(desc_is_code(&sys))              count_wrong++;
        if(desc_is_data(&sys))              count_wrong++;
        if(desc_is_writable_data(&sys))     count_wrong++;
        if(desc_is_readable_code(&sys))     count_wrong++;
        if(desc_is_conforming_code(&sys))   count_wrong++;
        if(desc_is_expand_down(&sys))       count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(code_data_type_bits_select_predicates) {
    u32 count_wrong_class = 0, count_wrong_data = 0, count_wrong_code = 0;
    for(u8 type=0; type<16; type++) {
        SegmentDescriptor seg = descriptor_of_type(true, type);
        bool code = (type & DESC_TYPE_CODE) != 0;       // bit 3 picks code or data
        bool bit1 = (type & 0x2) != 0;                  // W for data, R for code
        bool bit2 = (type & 0x4) != 0;                  // E for data, C for code

        // Never system, TSS or gate when S=1
        if(desc_is_system(&seg))    count_wrong_class++;
        if(desc_is_tss(&seg))       count_wrong_class++;
        if(desc_is_gate(&seg))      count_wrong_class++;
        if(desc_is_code(&seg) != code)  count_wrong_class++;
        if(desc_is_data(&seg) != !code) count_wrong_class++;

        // Data bits only count for data segments
        if(desc_is_writable_data(&seg) != (!code && bit1))  count_wrong_data++;
        if(desc_is_expand_down(&seg)   != (!code && bit2))  count_wrong_data++;

        // Code bits only count for code segments
        if(desc_is_readable_code(&seg)   != (code && bit1)) count_wrong_code++;
        if(desc_is_conforming_code(&seg) != (code && bit2)) count_wrong_code++;
    }
    TEST_ASSERT_EQ_U32(count_wrong_class, 0);
    TEST_ASSERT_EQ_U32(count_wrong_data, 0);
    TEST_ASSERT_EQ_U32(count_wrong_code, 0);
}
TEST_CASE(present_bit_does_not_change_type_checks) {
    // access = 0x09: P=0, S=0, type=9 (32-bit TSS)
    SegmentDescriptor tss = parse_descriptor(0x00000900, 0x00000067);
    TEST_ASSERT(!tss.present);
    TEST_ASSERT(desc_is_system(&tss));
    TEST_ASSERT(desc_is_tss(&tss));

    // access = 0x0E: P=0, S=0, type=0xE (32-bit interrupt gate)
    SegmentDescriptor gate = parse_descriptor(0x00000E00, 0x00000067);
    TEST_ASSERT(!gate.present);
    TEST_ASSERT(desc_is_gate(&gate));

    // access = 0x1A: P=0, S=1, type=0xA (readable code)
    SegmentDescriptor code = parse_descriptor(0x00001A00, 0x00000067);
    TEST_ASSERT(!code.present);
    TEST_ASSERT(desc_is_code(&code));
    TEST_ASSERT(desc_is_readable_code(&code));

    // access = 0x12: P=0, S=1, type=2 (writable data)
    SegmentDescriptor data = parse_descriptor(0x00001200, 0x00000067);
    TEST_ASSERT(!data.present);
    TEST_ASSERT(desc_is_data(&data));
    TEST_ASSERT(desc_is_writable_data(&data));
}
TEST_CASE(desc_type_name_distinct_for_defined_system_types) {
    // The twelve defined system types, 0x0, 0x8, 0xA and 0xD are reserved
    u8 defined[12] = {
        DESC_SYS_TSS16_AVAIL, DESC_SYS_LDT, DESC_SYS_TSS16_BUSY, DESC_SYS_CALLGATE16,
        DESC_SYS_TASKGATE, DESC_SYS_INTGATE16, DESC_SYS_TRAPGATE16, DESC_SYS_TSS32_AVAIL,
        DESC_SYS_TSS32_BUSY, DESC_SYS_CALLGATE32, DESC_SYS_INTGATE32, DESC_SYS_TRAPGATE32
    };
    SegmentDescriptor code = descriptor_of_type(true, 0xA);
    SegmentDescriptor data = descriptor_of_type(true, 0x2);

    // Every type code has a name, for S=0 and S=1
    u32 count_empty = 0;
    for(u8 type=0; type<16; type++) {
        SegmentDescriptor sys = descriptor_of_type(false, type);
        SegmentDescriptor seg = descriptor_of_type(true, type);
        if(desc_type_name(&sys) == NULL || desc_type_name(&sys)[0] == '\0') count_empty++;
        if(desc_type_name(&seg) == NULL || desc_type_name(&seg)[0] == '\0') count_empty++;
    }
    TEST_ASSERT_EQ_U32(count_empty, 0);
    if(count_empty != 0) return;    // the compares below need a name

    // Code and data are named differently
    TEST_ASSERT(strcmp(desc_type_name(&code), desc_type_name(&data)) != 0);

    // A defined system type shares its name with nothing else
    u32 count_same = 0;
    for(int i=0; i<12; i++) {
        SegmentDescriptor a = descriptor_of_type(false, defined[i]);
        if(strcmp(desc_type_name(&a), desc_type_name(&code)) == 0) count_same++;
        if(strcmp(desc_type_name(&a), desc_type_name(&data)) == 0) count_same++;
        for(int j=i+1; j<12; j++) {
            SegmentDescriptor b = descriptor_of_type(false, defined[j]);
            if(strcmp(desc_type_name(&a), desc_type_name(&b)) == 0) count_same++;
        }
    }
    TEST_ASSERT_EQ_U32(count_same, 0);
}
TEST_CASE(gate_parse_32bit_gates) {
    GateDescriptor gate;

    // Call gate: access = 0xEC (P=1, DPL=3, type=0xC)
    // hi: offset 31..16 = 0x1234, lo: selector = 0x00D8, offset 15..0 = 0x5678
    gate = parse_gate(0x1234EC00, 0x00D85678);
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_CALLGATE32);
    TEST_ASSERT_EQ_U32(gate.selector, 0x00D8);      // selector=0x00D8
    TEST_ASSERT_EQ_U32(gate.offset, 0x12345678);    // offset=0x12345678
    TEST_ASSERT_EQ_U32(gate.dpl, 3);
    TEST_ASSERT(gate.present);

    // Interrupt gate: access = 0x8E (P=1, DPL=0, type=0xE)
    gate = parse_gate(0x12348E00, 0x00085678);
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_INTGATE32);
    TEST_ASSERT_EQ_U32(gate.selector, 0x0008);      // selector=0x0008
    TEST_ASSERT_EQ_U32(gate.offset, 0x12345678);    // offset=0x12345678
    TEST_ASSERT_EQ_U32(gate.dpl, 0);
    TEST_ASSERT(gate.present);

    // Trap gate: access = 0xEF (P=1, DPL=3, type=0xF)
    gate = parse_gate(0x9ABCEF00, 0x0010DEF0);
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_TRAPGATE32);
    TEST_ASSERT_EQ_U32(gate.selector, 0x0010);      // selector=0x0010
    TEST_ASSERT_EQ_U32(gate.offset, 0x9ABCDEF0);    // offset=0x9ABCDEF0
    TEST_ASSERT_EQ_U32(gate.dpl, 3);
    TEST_ASSERT(gate.present);
}
TEST_CASE(gate_parse_call_gate_param_count) {
    GateDescriptor gate;

    // 32-bit call gate with count=5, the three bits above the count are set
    gate = parse_gate(0x1234ECE5, 0x00D85678);
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_CALLGATE32);
    TEST_ASSERT_EQ_U32(gate.param_count, 0x05);     // only the low 5 bits

    // Largest count
    gate = parse_gate(0x1234EC1F, 0x00D85678);
    TEST_ASSERT_EQ_U32(gate.param_count, 0x1F);

    // 16-bit call gate has a count too
    gate = parse_gate(0x0000E4E3, 0x00D85678);
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_CALLGATE16);
    TEST_ASSERT_EQ_U32(gate.param_count, 0x03);
}
TEST_CASE(gate_parse_16bit_gates_use_16bit_offset) {
    GateDescriptor gate;

    // The upper word of the descriptor is 0xFFFF and must not reach the offset

    // Call gate: access = 0xE4 (P=1, DPL=3, type=4)
    gate = parse_gate(0xFFFFE400, 0x00D85678);
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_CALLGATE16);
    TEST_ASSERT_EQ_U32(gate.selector, 0x00D8);      // selector=0x00D8
    TEST_ASSERT_EQ_U32(gate.offset, 0x00005678);    // offset=0x5678
    TEST_ASSERT_EQ_U32(gate.dpl, 3);

    // Interrupt gate: access = 0x86 (P=1, DPL=0, type=6)
    gate = parse_gate(0xFFFF8600, 0x00085678);
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_INTGATE16);
    TEST_ASSERT_EQ_U32(gate.offset, 0x00005678);    // offset=0x5678

    // Trap gate: access = 0x87 (P=1, DPL=0, type=7)
    gate = parse_gate(0xFFFF8700, 0x00085678);
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_TRAPGATE16);
    TEST_ASSERT_EQ_U32(gate.offset, 0x00005678);    // offset=0x5678
}
TEST_CASE(gate_parse_present_and_dpl) {
    GateDescriptor gate;

    // access = 0x2E: P=0, DPL=1, type=0xE
    gate = parse_gate(0x12342E00, 0x00085678);
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_INTGATE32);
    TEST_ASSERT_EQ_U32(gate.dpl, 1);
    TEST_ASSERT(!gate.present);

    // access = 0xCC: P=1, DPL=2, type=0xC
    gate = parse_gate(0x1234CC02, 0x00085678);
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_CALLGATE32);
    TEST_ASSERT_EQ_U32(gate.dpl, 2);
    TEST_ASSERT(gate.present);
}
TEST_CASE(gate_parse_task_gate_uses_selector_only) {
    // access = 0x85: P=1, DPL=0, type=5, the fields a task gate does not use hold junk
    GateDescriptor gate = parse_gate(0xDEAD85FF, 0x0028BEEF);

    // Expected
    TEST_ASSERT_EQ_U32(gate.type, DESC_SYS_TASKGATE);
    TEST_ASSERT_EQ_U32(gate.selector, 0x0028);      // TSS selector=0x0028
    TEST_ASSERT_EQ_U32(gate.dpl, 0);
    TEST_ASSERT(gate.present);
}
TEST_CASE(gate_parse_writes_every_field) {
    DescriptorRaw raw;
    GateDescriptor zeros, ones;

    // Task gate: offset and param_count are not used, but they must still be written
    raw.hi = 0xDEAD85FF;
    raw.lo = 0x0028BEEF;

    // Parse the same gate into a struct of zeros and a struct of ones
    memset(&zeros, 0, sizeof(zeros));
    ones.selector = 0xFFFF;
    ones.offset = 0xFFFFFFFF;
    ones.type = 0xFF;
    ones.dpl = 0xFF;
    ones.present = true;
    ones.param_count = 0xFF;
    gate_parse(&raw, &zeros);
    gate_parse(&raw, &ones);

    // Expected: both hold the same values
    TEST_ASSERT_EQ_U32(zeros.selector, ones.selector);
    TEST_ASSERT_EQ_U32(zeros.offset, ones.offset);
    TEST_ASSERT_EQ_U32(zeros.type, ones.type);
    TEST_ASSERT_EQ_U32(zeros.dpl, ones.dpl);
    TEST_ASSERT_EQ_U32(zeros.present, ones.present);
    TEST_ASSERT_EQ_U32(zeros.param_count, ones.param_count);

    // 32-bit interrupt gate: param_count is not used
    raw.hi = 0x12348E00;
    raw.lo = 0x00085678;
    memset(&zeros, 0, sizeof(zeros));
    ones.selector = 0xFFFF;
    ones.offset = 0xFFFFFFFF;
    ones.type = 0xFF;
    ones.dpl = 0xFF;
    ones.present = true;
    ones.param_count = 0xFF;
    gate_parse(&raw, &zeros);
    gate_parse(&raw, &ones);

    // Expected: both hold the same values
    TEST_ASSERT_EQ_U32(zeros.selector, ones.selector);
    TEST_ASSERT_EQ_U32(zeros.offset, ones.offset);
    TEST_ASSERT_EQ_U32(zeros.type, ones.type);
    TEST_ASSERT_EQ_U32(zeros.dpl, ones.dpl);
    TEST_ASSERT_EQ_U32(zeros.present, ones.present);
    TEST_ASSERT_EQ_U32(zeros.param_count, ones.param_count);
}
TEST_CASE(table_limit_covers_last_byte_of_entry) {
    fixture_init(MEM_EXTENDED_BASE);
    // Five entries, last valid byte is 0x27
    cpu.gdtr.limit = 0x27;

    // Expected
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x08));     // bytes 0x08..0x0F
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x20));     // bytes 0x20..0x27, ends on the limit
    TEST_ASSERT(!descriptor_in_table_limit(&cpu, 0x28));    // first entry after the table

    // One byte shorter, the last entry is cut
    cpu.gdtr.limit = 0x26;

    // Expected
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x18));     // bytes 0x18..0x1F
    TEST_ASSERT(!descriptor_in_table_limit(&cpu, 0x20));    // byte 0x27 is outside
    fixture_destroy();
}
TEST_CASE(table_limit_ignores_rpl_bits) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.gdtr.limit = 0x27;

    // Same entries with RPL=3
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x23));     // index 4, inside
    TEST_ASSERT(!descriptor_in_table_limit(&cpu, 0x2B));    // index 5, outside
    fixture_destroy();
}
TEST_CASE(table_limit_smallest_and_largest_gdt) {
    fixture_init(MEM_EXTENDED_BASE);
    // limit=0: one valid byte, not enough for an entry
    cpu.gdtr.limit = 0x0000;
    TEST_ASSERT(!descriptor_in_table_limit(&cpu, 0x00));

    // limit=7: exactly one entry
    cpu.gdtr.limit = 0x0007;
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x00));
    TEST_ASSERT(!descriptor_in_table_limit(&cpu, 0x08));

    // limit=0xFFFF: all 8192 entries
    cpu.gdtr.limit = 0xFFFF;
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x0008));
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0xFFF8));   // last entry, bytes 0xFFF8..0xFFFF
    fixture_destroy();
}
TEST_CASE(table_limit_ldt_selector_uses_ldtr) {
    fixture_init(MEM_EXTENDED_BASE);
    // GDT of five entries, LDT of three entries
    cpu.gdtr.limit = 0x27;
    cpu.ldtr.valid = true;
    cpu.ldtr.limit = 0x17;

    // Expected: TI=1 is checked against the LDT limit
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x04));     // LDT index 0
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x14));     // LDT index 2, ends on the limit
    TEST_ASSERT(!descriptor_in_table_limit(&cpu, 0x1C));    // LDT index 3, outside
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x17));     // LDT index 2 with RPL=3

    // Expected: TI=0 with the same index is still checked against the GDT limit
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x18));     // GDT index 3, inside
    fixture_destroy();
}
TEST_CASE(table_limit_ldt_not_loaded_is_out_of_range) {
    fixture_init(MEM_EXTENDED_BASE);
    // No LDT is loaded, the limit left in the cache does not count
    cpu.gdtr.limit = 0xFFFF;
    cpu.ldtr.valid = false;
    cpu.ldtr.limit = 0xFFFF;

    // Expected
    TEST_ASSERT(!descriptor_in_table_limit(&cpu, 0x04));    // LDT index 0
    TEST_ASSERT(!descriptor_in_table_limit(&cpu, 0x0C));    // LDT index 1
    TEST_ASSERT(descriptor_in_table_limit(&cpu, 0x08));     // GDT selectors are not affected
    fixture_destroy();
}
TEST_CASE(descriptor_fetch_reads_entry_and_returns_its_address) {
    fixture_init(MEM_EXTENDED_BASE);
    FetchArgs args;
    memset(&args, 0, sizeof(args));

    // Initial values: every byte of entry 0x10 is different
    load_grub_gdt(&cpu);
    write_table_entry(&cpu, cpu.gdtr.base, 0x10, 0x9A53B2BC, 0x56781234);

    // Fetch selector 0x10
    args.selector = 0x10;
    args.fault_vector = EXC_GP;
    args.fault_error_code = 0x10;
    RaisedException exc = exception_wrapper(descriptor_fetch_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(args.raw.lo, 0x56781234);        // bytes 0..3
    TEST_ASSERT_EQ_U32(args.raw.hi, 0x9A53B2BC);        // bytes 4..7
    TEST_ASSERT_EQ_U32(args.address, 0x8E84 + 0x10);    // linear address of the entry

    // Fetch the last entry
    args.selector = 0x20;
    exc = exception_wrapper(descriptor_fetch_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(args.raw.lo, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(args.raw.hi, 0x00009200);
    TEST_ASSERT_EQ_U32(args.address, 0x8E84 + 0x20);
    fixture_destroy();
}
TEST_CASE(descriptor_fetch_ignores_rpl_bits) {
    fixture_init(MEM_EXTENDED_BASE);
    FetchArgs args;
    memset(&args, 0, sizeof(args));
    load_grub_gdt(&cpu);

    // Fetch selector 0x0B: index 1 with RPL=3
    args.selector = 0x0B;
    args.fault_vector = EXC_GP;
    args.fault_error_code = 0x08;
    RaisedException exc = exception_wrapper(descriptor_fetch_wrapper, (void *) &args);

    // Expected: same entry as selector 0x08
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(args.raw.lo, 0x0000FFFF);
    TEST_ASSERT_EQ_U32(args.raw.hi, 0x00CF9A00);
    TEST_ASSERT_EQ_U32(args.address, 0x8E84 + 0x08);
    fixture_destroy();
}
TEST_CASE(descriptor_fetch_does_not_write_the_table) {
    fixture_init(MEM_EXTENDED_BASE);
    FetchArgs args;
    memset(&args, 0, sizeof(args));
    load_grub_gdt(&cpu);

    // Fetch selector 0x10, its Accessed bit is clear
    args.selector = 0x10;
    args.fault_vector = EXC_GP;
    args.fault_error_code = 0x10;
    exception_wrapper(descriptor_fetch_wrapper, (void *) &args);

    // Expected: the entry in memory is unchanged, the Accessed bit is set by the load and not by the fetch
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x10),     0x0000FFFF);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x10 + 4), 0x00CF9200);
    fixture_destroy();
}
TEST_CASE(descriptor_fetch_outside_limit_raises_callers_fault) {
    fixture_init(MEM_EXTENDED_BASE);
    FetchArgs args;
    memset(&args, 0, sizeof(args));
    load_grub_gdt(&cpu);

    // Fetch selector 0x28 as a segment load would: #GP with the selector
    args.selector = 0x28;
    args.fault_vector = EXC_GP;
    args.fault_error_code = 0x28;
    RaisedException exc = exception_wrapper(descriptor_fetch_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x28);

    // Fetch it again as a task switch would: #TS with the selector and EXT set
    args.fault_vector = EXC_TS;
    args.fault_error_code = 0x29;
    exc = exception_wrapper(descriptor_fetch_wrapper, (void *) &args);

    // Expected: vector and error code are the caller's, they are not worked out again
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_TS);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x29);
    fixture_destroy();
}
TEST_CASE(descriptor_fetch_ldt_selector_reads_from_ldt) {
    fixture_init(MEM_EXTENDED_BASE);
    FetchArgs args;
    memset(&args, 0, sizeof(args));

    // Initial values: LDT of two entries at 0x9000
    load_grub_gdt(&cpu);
    cpu.ldtr.valid = true;
    cpu.ldtr.base = 0x9000;
    cpu.ldtr.limit = 0x0F;
    write_table_entry(&cpu, cpu.ldtr.base, 0x08, 0x1140F322, 0x33440FFF);

    // Fetch selector 0x0C: index 1 with TI=1
    args.selector = 0x0C;
    args.fault_vector = EXC_GP;
    args.fault_error_code = 0x0C;
    RaisedException exc = exception_wrapper(descriptor_fetch_wrapper, (void *) &args);

    // Expected: entry 1 of the LDT, not entry 1 of the GDT
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(args.raw.lo, 0x33440FFF);
    TEST_ASSERT_EQ_U32(args.raw.hi, 0x1140F322);
    TEST_ASSERT_EQ_U32(args.address, 0x9000 + 0x08);
    fixture_destroy();
}
TEST_CASE(descriptor_fetch_ldt_not_loaded_raises_callers_fault) {
    fixture_init(MEM_EXTENDED_BASE);
    FetchArgs args;
    memset(&args, 0, sizeof(args));
    load_grub_gdt(&cpu);
    cpu.ldtr.valid = false;

    // Fetch selector 0x0C: index 1 with TI=1
    args.selector = 0x0C;
    args.fault_vector = EXC_GP;
    args.fault_error_code = 0x0C;
    RaisedException exc = exception_wrapper(descriptor_fetch_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x0C);
    fixture_destroy();
}
TEST_CASE(set_accessed_sets_bit_0_of_access_byte) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: every byte of entry 0x10 is different, access=0xB2
    load_grub_gdt(&cpu);
    write_table_entry(&cpu, cpu.gdtr.base, 0x10, 0x9A53B2BC, 0x56781234);

    descriptor_set_accessed(&cpu, cpu.gdtr.base + 0x10);

    // Expected
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x10 + 5), 0xB3);            // access=0xB3
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x10),     0x56781234);     // low dword unchanged
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x10 + 4), 0x9A53B3BC);     // only bit 8 of the high dword
    fixture_destroy();
}
TEST_CASE(set_accessed_leaves_neighbour_entries_alone) {
    fixture_init(MEM_EXTENDED_BASE);
    load_grub_gdt(&cpu);

    descriptor_set_accessed(&cpu, cpu.gdtr.base + 0x10);

    // Expected: entry 0x10 has the bit
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x10 + 4), 0x00CF9300);

    // Expected: entry 0x08 before it and entry 0x18 after it are unchanged
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x08),     0x0000FFFF);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x08 + 4), 0x00CF9A00);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x18),     0x0000FFFF);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x18 + 4), 0x00009E00);
    fixture_destroy();
}
TEST_CASE(set_accessed_keeps_bit_when_already_set) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: access=0x9B, readable code that is already accessed
    load_grub_gdt(&cpu);
    write_table_entry(&cpu, cpu.gdtr.base, 0x08, 0x00CF9B00, 0x0000FFFF);

    descriptor_set_accessed(&cpu, cpu.gdtr.base + 0x08);

    // Expected: the entry is the same as before
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x08),     0x0000FFFF);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x08 + 4), 0x00CF9B00);
    fixture_destroy();
}
TEST_CASE(expand_down_limit_range_with_b_bit) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong_b0 = 0, count_wrong_b1 = 0;
    // Each row: offset, size, 1 when the access is inside the segment
    const u32 small_stack[10][3] = {
        {0x00000000, 1, 0}, {0x00000FFF, 1, 0}, {0x00000FFF, 2, 0}, {0x00001000, 1, 1}, {0x0000FFFF, 1, 1},
        {0x0000FFFE, 2, 1}, {0x0000FFFF, 2, 0}, {0x0000FFFC, 4, 1}, {0x0000FFFD, 4, 0}, {0x00010000, 1, 0}
    };
    const u32 big_stack[10][3] = {
        {0x00000000, 1, 0}, {0x00000FFF, 1, 0}, {0x00000FFF, 2, 0}, {0x00001000, 1, 1}, {0x0000FFFF, 2, 1},
        {0x00010000, 1, 1}, {0xFFFFFFFF, 1, 1}, {0xFFFFFFFF, 2, 0}, {0xFFFFFFFC, 4, 1}, {0xFFFFFFFD, 4, 0}
    };

    // Initial values: DS is a writable expand-down data segment, limit=0x0FFF
    cpu.seg[SEG_DS].type = 0x7;
    cpu.seg[SEG_DS].s = true;
    cpu.seg[SEG_DS].valid = true;
    cpu.seg[SEG_DS].limit = 0x0FFF;

    // B=0: valid offsets are 0x1000 to 0xFFFF
    cpu.seg[SEG_DS].db = 0;
    for(u8 i=0; i<10; i++)
        if(offset_in_limit(small_stack[i][0], small_stack[i][1]) != (small_stack[i][2] == 1)) count_wrong_b0++;

    // B=1: valid offsets are 0x1000 to 0xFFFFFFFF
    cpu.seg[SEG_DS].db = 1;
    for(u8 i=0; i<10; i++)
        if(offset_in_limit(big_stack[i][0], big_stack[i][1]) != (big_stack[i][2] == 1)) count_wrong_b1++;

    // Assert
    TEST_ASSERT_EQ_U32(count_wrong_b0, 0);
    TEST_ASSERT_EQ_U32(count_wrong_b1, 0);
    fixture_destroy();
}
TEST_CASE(null_selector_into_ss_faults_into_ds_defers) {
    fixture_init(MEM_EXTENDED_BASE);
    LoadArgs args;

    // Initial values: protected mode at CPL=0, SS and DS hold the 32-bit data segment
    load_grub_gdt(&cpu);
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);
    cpu_set_cpl(&cpu, 0);
    cpu.seg[SEG_SS].selector = 0x10;
    cpu.seg[SEG_SS].limit = 0xFFFFFFFF;
    cpu.seg[SEG_SS].valid = true;
    cpu.seg[SEG_DS].selector = 0x10;
    cpu.seg[SEG_DS].limit = 0xFFFFFFFF;
    cpu.seg[SEG_DS].valid = true;
    cpu.seg[SEG_ES].selector = 0x10;
    cpu.seg[SEG_ES].valid = true;

    // Load SS with selector 0x0000
    args.reg = SEG_SS;
    args.selector = 0x0000;
    RaisedException exc = exception_wrapper(segment_load_wrapper, (void *) &args);

    // Expected: #GP(0), SS is the same as before
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x10);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].limit, 0xFFFFFFFF);
    TEST_ASSERT(cpu.seg[SEG_SS].valid);

    // Load SS with selector 0x0003: still null, the RPL bits do not count
    args.selector = 0x0003;
    exc = exception_wrapper(segment_load_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x10);

    // Load DS with selector 0x0000
    args.reg = SEG_DS;
    args.selector = 0x0000;
    exc = exception_wrapper(segment_load_wrapper, (void *) &args);

    // Expected: no fault now, the register holds the selector and is marked not usable
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0x0000);
    TEST_ASSERT(!cpu.seg[SEG_DS].valid);

    // Load ES with selector 0x0003
    args.reg = SEG_ES;
    args.selector = 0x0003;
    exc = exception_wrapper(segment_load_wrapper, (void *) &args);

    // Expected: the selector is kept with its RPL bits
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_ES].selector, 0x0003);
    TEST_ASSERT(!cpu.seg[SEG_ES].valid);

    // Expected: the null descriptor in the GDT is not marked accessed
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 4), 0x00000000);
    fixture_destroy();
}
TEST_CASE(real_mode_load_keeps_limit_and_rights) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu.seg[SEG_DS].limit = 0x12345;
    cpu.seg[SEG_DS].type = 0x2;
    cpu.seg[SEG_DS].dpl = 1;
    cpu.seg[SEG_DS].valid = false;

    segment_load_real_mode(&cpu, SEG_DS, 0x1234);
    // Assert
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0x1234);   // selector=0x1234
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].base, 0x12340);      // base=0x12340
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].type, 0x2);          // limit/type/dpl unchanged
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].dpl, 0x1);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].limit, 0x12345);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].valid, true);        // valid=true
    fixture_destroy();
}
TEST_CASE(accessed_bit_written_on_every_load) {
    fixture_init(MEM_EXTENDED_BASE);
    LoadArgs args;

    // Initial values: protected mode at CPL=0, entry 0x18 is data that is not present
    load_grub_gdt(&cpu);
    write_table_entry(&cpu, cpu.gdtr.base, 0x18, 0x00CF1200, 0x0000FFFF);
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);
    cpu_set_cpl(&cpu, 0);

    // Load DS with selector 0x10, access=0x92
    args.reg = SEG_DS;
    args.selector = 0x10;
    RaisedException exc = exception_wrapper(segment_load_wrapper, (void *) &args);

    // Expected: bit set in the table and in the register
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x10 + 5), 0x93);    // access=0x93
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].type, 0x3);                      // type=0x3
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].limit, 0xFFFFFFFF);
    TEST_ASSERT(cpu.seg[SEG_DS].valid);

    // Load ES with the same selector, the bit is already set
    args.reg = SEG_ES;
    exc = exception_wrapper(segment_load_wrapper, (void *) &args);

    // Expected: the entry is the same as after the first load
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x10),     0x0000FFFF);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x10 + 4), 0x00CF9300);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_ES].type, 0x3);

    // Load SS with selector 0x20, access=0x92
    args.reg = SEG_SS;
    args.selector = 0x20;
    exc = exception_wrapper(segment_load_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x20 + 5), 0x93);    // access=0x93
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].type, 0x3);

    // Load FS with selector 0x18, the load faults
    args.reg = SEG_FS;
    args.selector = 0x18;
    exc = exception_wrapper(segment_load_wrapper, (void *) &args);

    // Expected: #NP(0x18), the bit is not written when the load faults
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_NP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x18);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x18 + 5), 0x12);    // access=0x12

    // Expected: entry 0x08 was never loaded
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x08 + 5), 0x9A);    // access=0x9A
    fixture_destroy();
}
TEST_CASE(ldtr_load_caches_selector_base_and_limit) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x28;
    load_ldt_gdt(&cpu);
    cpu.ldtr.valid = false;

    // Load LDTR with selector 0x28
    RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.ldtr.selector, 0x28);
    TEST_ASSERT_EQ_U32(cpu.ldtr.base, 0x5000);      // base=0x5000
    TEST_ASSERT_EQ_U32(cpu.ldtr.limit, 0x67);       // limit=0x67
    TEST_ASSERT(cpu.ldtr.valid);
    fixture_destroy();
}
TEST_CASE(ldtr_load_scales_limit_by_granularity) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x48;
    load_ldt_gdt(&cpu);
    cpu.ldtr.valid = false;

    // Load LDTR with selector 0x48: G=1, raw limit=1
    RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.ldtr.base, 0x123000);    // base=0x123000
    TEST_ASSERT_EQ_U32(cpu.ldtr.limit, 0x1FFF);     // limit=0x1FFF
    TEST_ASSERT(cpu.ldtr.valid);
    fixture_destroy();
}
TEST_CASE(ldtr_load_null_selector_marks_ldtr_invalid) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x0000;
    load_ldt_gdt(&cpu);
    set_ldtr(&cpu, 0x28, 0x5000, 0x67);

    // Load LDTR with selector 0x0000
    RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected: no fault, a selector with TI=1 is out of range from now on
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(!cpu.ldtr.valid);
    TEST_ASSERT_EQ_U32(cpu.ldtr.selector, 0x0000);
    TEST_ASSERT(!descriptor_in_table_limit(&cpu, 0x04));

    // Load LDTR with selector 0x0003: still null, the RPL bits do not count
    set_ldtr(&cpu, 0x28, 0x5000, 0x67);
    selector = 0x0003;
    exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT(!cpu.ldtr.valid);
    fixture_destroy();
}
TEST_CASE(ldtr_load_ldt_selector_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x0C;
    load_ldt_gdt(&cpu);

    // Initial values: an LDT is loaded and its entry 1 is itself a valid LDT descriptor
    set_ldtr(&cpu, 0x28, 0x5000, 0x67);
    write_table_entry(&cpu, 0x5000, 0x08, 0x00008200, 0x90000067);

    // Load LDTR with selector 0x0C: TI=1, index 1
    RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected: the selector must point into the GDT
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x0C);
    TEST_ASSERT_EQ_U32(cpu.ldtr.base, 0x5000);

    // Load LDTR with selector 0x04: TI=1, index 0 is not the null selector
    selector = 0x04;
    exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x04);
    fixture_destroy();
}
TEST_CASE(ldtr_load_outside_gdt_limit_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x50;
    load_ldt_gdt(&cpu);

    // Load LDTR with selector 0x50, the GDT limit is 0x4F
    RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x50);
    fixture_destroy();
}
TEST_CASE(ldtr_load_other_types_raise_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    load_ldt_gdt(&cpu);

    // Code, data with type=2, 16-bit code, 16-bit data, TSS, call gate
    u16 selectors[6] = {0x08, 0x10, 0x18, 0x20, 0x38, 0x40};
    for(u8 i=0; i<6; i++) {
        cpu.ldtr.valid = false;
        RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selectors[i]);
        if(!exc.raised) count_wrong++;
        if(exc.vector != EXC_GP) count_wrong++;
        if(exc.error_code != selectors[i]) count_wrong++;
        if(cpu.ldtr.valid) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(ldtr_load_not_present_raises_np_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x30;
    load_ldt_gdt(&cpu);
    cpu.ldtr.valid = false;

    // Load LDTR with selector 0x30, P=0
    RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_NP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x30);
    TEST_ASSERT(!cpu.ldtr.valid);
    fixture_destroy();
}
TEST_CASE(ldtr_load_error_code_drops_rpl_bits) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x13;
    load_ldt_gdt(&cpu);

    // Load LDTR with selector 0x13: the data segment at index 2 with RPL=3
    RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x10);
    fixture_destroy();
}
TEST_CASE(ldtr_load_fault_keeps_old_ldtr) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    load_ldt_gdt(&cpu);
    set_ldtr(&cpu, 0x48, 0x123000, 0x1FFF);

    // Every load here faults: TI=1, outside the GDT, data, TSS, call gate, not present
    u16 selectors[6] = {0x2C, 0x50, 0x10, 0x38, 0x40, 0x30};
    for(u8 i=0; i<6; i++) {
        RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selectors[i]);
        if(!exc.raised) count_wrong++;
        // LDTR is the same as before the load
        if(cpu.ldtr.selector != 0x48) count_wrong++;
        if(cpu.ldtr.base != 0x123000) count_wrong++;
        if(cpu.ldtr.limit != 0x1FFF) count_wrong++;
        if(!cpu.ldtr.valid) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(ldtr_load_does_not_write_the_gdt) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x28;
    load_ldt_gdt(&cpu);

    // Load LDTR with selector 0x28, access=0x82
    RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected: bit 0 of a system type is not an Accessed bit, the entry is the same as before
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x28),     0x50000067);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x28 + 4), 0x00008200);     // access=0x82
    fixture_destroy();
}
TEST_CASE(ldtr_load_keeps_segment_registers) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x28;
    load_ldt_gdt(&cpu);

    // Initial values: DS holds a selector from the old LDT
    cpu.seg[SEG_DS].selector = 0x0C;
    cpu.seg[SEG_DS].base = 0x00ABC000;
    cpu.seg[SEG_DS].limit = 0x0FFF;
    cpu.seg[SEG_DS].valid = true;

    // Load LDTR with selector 0x28
    RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0x0C);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].base, 0x00ABC000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].limit, 0x0FFF);
    TEST_ASSERT(cpu.seg[SEG_DS].valid);
    fixture_destroy();
}
TEST_CASE(ldtr_loaded_table_serves_ti_selectors) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x28;
    LoadArgs args;
    load_ldt_gdt(&cpu);
    cpu.ldtr.valid = false;

    // Initial values: entry 1 of the LDT at 0x5000 is a data segment, base=0x00440000, limit=0x0FFF
    write_table_entry(&cpu, 0x5000, 0x08, 0x00409244, 0x00000FFF);

    // Load LDTR with selector 0x28, then DS with selector 0x0C: TI=1, index 1
    RaisedException exc = exception_wrapper(ldtr_load_wrapper, (void *) &selector);
    TEST_ASSERT(!exc.raised);
    args.reg = SEG_DS;
    args.selector = 0x0C;
    exc = exception_wrapper(segment_load_wrapper, (void *) &args);

    // Expected: DS comes from the LDT entry, not from entry 1 of the GDT
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0x0C);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].base, 0x00440000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].limit, 0x0FFF);
    fixture_destroy();
}
TEST_CASE(set_tss_busy_sets_bit_1_of_access_byte) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: 32-bit TSS with access=0x89, 16-bit TSS with access=0x81
    write_table_entry(&cpu, 0x9000, 0x08, 0x00008900, 0x70000067);
    write_table_entry(&cpu, 0x9000, 0x10, 0x00008100, 0x7800002B);

    descriptor_set_tss_busy(&cpu, 0x9008, true);
    descriptor_set_tss_busy(&cpu, 0x9010, true);

    // Expected
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x9008 + 5), 0x8B);       // access=0x8B
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x9010 + 5), 0x83);       // access=0x83
    fixture_destroy();
}
TEST_CASE(set_tss_busy_false_clears_the_bit) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: busy 32-bit TSS with access=0x8B, busy 16-bit TSS with access=0x83
    write_table_entry(&cpu, 0x9000, 0x08, 0x00008B00, 0x70000067);
    write_table_entry(&cpu, 0x9000, 0x10, 0x00008300, 0x7800002B);

    descriptor_set_tss_busy(&cpu, 0x9008, false);
    descriptor_set_tss_busy(&cpu, 0x9010, false);

    // Expected
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x9008 + 5), 0x89);       // access=0x89
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x9010 + 5), 0x81);       // access=0x81
    fixture_destroy();
}
TEST_CASE(set_tss_busy_keeps_other_bits_of_the_entry) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: 32-bit TSS with DPL=3, base=0x12345678, G=1, AVL=1
    write_table_entry(&cpu, 0x9000, 0x08, 0x1290E934, 0x5678FFFF);

    descriptor_set_tss_busy(&cpu, 0x9008, true);

    // Expected: only the busy bit is different
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x9008),     0x5678FFFF);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x9008 + 4), 0x1290EB34);    // access=0xEB

    descriptor_set_tss_busy(&cpu, 0x9008, false);

    // Expected: back to the entry as written
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x9008),     0x5678FFFF);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x9008 + 4), 0x1290E934);    // access=0xE9
    fixture_destroy();
}
TEST_CASE(set_tss_busy_leaves_neighbour_entries_alone) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: three available TSS entries in a row
    write_table_entry(&cpu, 0x9000, 0x08, 0x00008900, 0x70000067);
    write_table_entry(&cpu, 0x9000, 0x10, 0x00008900, 0x72000067);
    write_table_entry(&cpu, 0x9000, 0x18, 0x00008900, 0x74000067);

    descriptor_set_tss_busy(&cpu, 0x9010, true);

    // Expected
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x9008 + 4), 0x00008900);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x9010 + 4), 0x00008B00);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x9018 + 4), 0x00008900);
    fixture_destroy();
}
TEST_CASE(set_tss_busy_same_state_keeps_the_byte) {
    fixture_init(MEM_EXTENDED_BASE);
    // Initial values: one busy and one available TSS
    write_table_entry(&cpu, 0x9000, 0x08, 0x00008B00, 0x70000067);
    write_table_entry(&cpu, 0x9000, 0x10, 0x00008900, 0x72000067);

    descriptor_set_tss_busy(&cpu, 0x9008, true);
    descriptor_set_tss_busy(&cpu, 0x9010, false);

    // Expected
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x9008 + 5), 0x8B);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x9010 + 5), 0x89);
    fixture_destroy();
}
TEST_CASE(tr_load_caches_selector_base_and_limit) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x28;
    load_tss_gdt(&cpu);
    cpu.tr.valid = false;

    // Load TR with selector 0x28
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.tr.selector, 0x28);
    TEST_ASSERT_EQ_U32(cpu.tr.base, 0x7000);        // base=0x7000
    TEST_ASSERT_EQ_U32(cpu.tr.limit, 0x67);         // limit=0x67
    TEST_ASSERT(cpu.tr.valid);
    fixture_destroy();
}
TEST_CASE(tr_load_marks_tss_busy_in_gdt_and_in_cache) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x28;
    load_tss_gdt(&cpu);

    // Load TR with selector 0x28, access=0x89
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected: busy bit set in the table and in the register, the rest of the entry is the same
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x28),     0x70000067);
    TEST_ASSERT_EQ_U32(mem_read32(cpu.mem, 0x8E84 + 0x28 + 4), 0x00008B00);     // access=0x8B
    TEST_ASSERT_EQ_U32(cpu.tr.type, DESC_SYS_TSS32_BUSY);                       // type=0xB
    fixture_destroy();
}
TEST_CASE(tr_load_accepts_16bit_tss) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x30;
    load_tss_gdt(&cpu);
    cpu.tr.valid = false;

    // Load TR with selector 0x30, access=0x81
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.tr.base, 0x7800);        // base=0x7800
    TEST_ASSERT_EQ_U32(cpu.tr.limit, 0x2B);         // limit=0x2B
    TEST_ASSERT_EQ_U32(cpu.tr.type, DESC_SYS_TSS16_BUSY);                       // type=0x3
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x30 + 5), 0x83);            // access=0x83
    fixture_destroy();
}
TEST_CASE(tr_load_scales_limit_and_ignores_dpl) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x50;
    load_tss_gdt(&cpu);
    cpu.tr.valid = false;

    // Load TR with selector 0x50: DPL=3, G=1, raw limit=1
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.tr.base, 0x123000);      // base=0x123000
    TEST_ASSERT_EQ_U32(cpu.tr.limit, 0x1FFF);       // limit=0x1FFF
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x50 + 5), 0xEB);            // access=0xEB
    fixture_destroy();
}
TEST_CASE(tr_load_null_selector_raises_gp_0) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x0000;
    load_tss_gdt(&cpu);
    set_tr(&cpu, 0x28, 0x7000, 0x67);

    // Load TR with selector 0x0000
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected: a fault, TR is the same as before
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    TEST_ASSERT_EQ_U32(cpu.tr.selector, 0x28);
    TEST_ASSERT(cpu.tr.valid);
    fixture_destroy();
}
TEST_CASE(tr_load_ldt_selector_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x0C;
    load_tss_gdt(&cpu);

    // Initial values: an LDT is loaded and its entry 1 is itself an available TSS
    cpu.ldtr.base = 0x5000;
    cpu.ldtr.limit = 0x67;
    cpu.ldtr.valid = true;
    write_table_entry(&cpu, 0x5000, 0x08, 0x00008900, 0x90000067);
    cpu.tr.valid = false;

    // Load TR with selector 0x0C: TI=1, index 1
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected: the selector must point into the GDT
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x0C);
    TEST_ASSERT(!cpu.tr.valid);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x5008 + 5), 0x89);       // access=0x89, not busy
    fixture_destroy();
}
TEST_CASE(tr_load_outside_gdt_limit_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x60;
    load_tss_gdt(&cpu);

    // Load TR with selector 0x60, the GDT limit is 0x5F
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x60);
    fixture_destroy();
}
TEST_CASE(tr_load_other_types_raise_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    load_tss_gdt(&cpu);

    // Code, data, read-only data with type=1, LDT, call gate
    u16 selectors[5] = {0x08, 0x10, 0x18, 0x20, 0x48};
    for(u8 i=0; i<5; i++) {
        cpu.tr.valid = false;
        u8 prev_access = mem_read8(cpu.mem, 0x8E84 + selectors[i] + 5);
        RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selectors[i]);
        if(!exc.raised) count_wrong++;
        if(exc.vector != EXC_GP) count_wrong++;
        if(exc.error_code != selectors[i]) count_wrong++;
        if(cpu.tr.valid) count_wrong++;
        if(mem_read8(cpu.mem, 0x8E84 + selectors[i] + 5) != prev_access) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(tr_load_busy_tss_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x38;
    load_tss_gdt(&cpu);
    cpu.tr.valid = false;

    // Load TR with selector 0x38, a busy 32-bit TSS
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x38);
    TEST_ASSERT(!cpu.tr.valid);

    // Load TR with selector 0x58, a busy 16-bit TSS
    selector = 0x58;
    exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x58);
    TEST_ASSERT(!cpu.tr.valid);
    fixture_destroy();
}
TEST_CASE(tr_load_same_tss_twice_raises_gp_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x28;
    load_tss_gdt(&cpu);

    // Load TR with selector 0x28 two times, the first load marks it busy
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);
    TEST_ASSERT(!exc.raised);
    exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x28);
    fixture_destroy();
}
TEST_CASE(tr_load_not_present_raises_np_selector) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x40;
    load_tss_gdt(&cpu);
    cpu.tr.valid = false;

    // Load TR with selector 0x40, P=0
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected: not marked busy
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_NP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x40);
    TEST_ASSERT(!cpu.tr.valid);
    TEST_ASSERT_EQ_U32(mem_read8(cpu.mem, 0x8E84 + 0x40 + 5), 0x09);            // access=0x09
    fixture_destroy();
}
TEST_CASE(tr_load_error_code_drops_rpl_bits) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x13;
    load_tss_gdt(&cpu);

    // Load TR with selector 0x13: the data segment at index 2 with RPL=3
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0x10);
    fixture_destroy();
}
TEST_CASE(tr_load_fault_keeps_old_tr) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    load_tss_gdt(&cpu);
    set_tr(&cpu, 0x50, 0x123000, 0x1FFF);

    // Every load here faults: null, TI=1, outside the GDT, data, LDT, busy, not present, call gate
    u16 selectors[8] = {0x00, 0x2C, 0x60, 0x10, 0x20, 0x38, 0x40, 0x48};
    for(u8 i=0; i<8; i++) {
        RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selectors[i]);
        if(!exc.raised) count_wrong++;
        // TR is the same as before the load
        if(cpu.tr.selector != 0x50) count_wrong++;
        if(cpu.tr.base != 0x123000) count_wrong++;
        if(cpu.tr.limit != 0x1FFF) count_wrong++;
        if(!cpu.tr.valid) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(tr_load_keeps_ldtr_and_segment_registers) {
    fixture_init(MEM_EXTENDED_BASE);
    u16 selector = 0x28;
    load_tss_gdt(&cpu);

    // Initial values
    cpu.ldtr.selector = 0x20;
    cpu.ldtr.base = 0x5000;
    cpu.ldtr.valid = true;
    cpu.seg[SEG_DS].selector = 0x10;
    cpu.seg[SEG_DS].base = 0x00ABC000;
    u32 prev_cr0 = cpu.cr[CREG_CR0];

    // Load TR with selector 0x28
    RaisedException exc = exception_wrapper(tr_load_wrapper, (void *) &selector);

    // Expected: no task switch, nothing is loaded from the TSS
    TEST_ASSERT(!exc.raised);
    TEST_ASSERT_EQ_U32(cpu.ldtr.selector, 0x20);
    TEST_ASSERT_EQ_U32(cpu.ldtr.base, 0x5000);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0x10);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].base, 0x00ABC000);
    TEST_ASSERT_EQ_U32(cpu.cr[CREG_CR0], prev_cr0);
    fixture_destroy();
}
TEST_CASE(invalidate_nulls_ring0_data_on_return_to_ring3) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);

    // Initial values: the four data registers hold ring 0 data
    u8 reg[4] = {SEG_DS, SEG_ES, SEG_FS, SEG_GS};
    for(u8 i=0; i<4; i++) set_cached_segment(&cpu, reg[i], 0x10, 0x3, 0);

    segment_invalidate_for_cpl(&cpu, 3);

    // Expected
    for(u8 i=0; i<4; i++) {
        if(cpu.seg[reg[i]].valid) count_wrong++;
        if(cpu.seg[reg[i]].selector != 0) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(invalidate_keeps_ring3_data) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);

    // Initial values
    u8 reg[4] = {SEG_DS, SEG_ES, SEG_FS, SEG_GS};
    for(u8 i=0; i<4; i++) set_cached_segment(&cpu, reg[i], 0x23, 0x3, 3);

    segment_invalidate_for_cpl(&cpu, 3);

    // Expected
    for(u8 i=0; i<4; i++) {
        if(!cpu.seg[reg[i]].valid) count_wrong++;
        if(cpu.seg[reg[i]].selector != 0x23) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(invalidate_decides_each_register_alone) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);

    // Initial values
    set_cached_segment(&cpu, SEG_DS, 0x10, 0x3, 0);     // ring 0 data
    set_cached_segment(&cpu, SEG_ES, 0x23, 0x3, 3);     // ring 3 data
    set_cached_segment(&cpu, SEG_FS, 0x10, 0x1, 0);     // ring 0 read-only data
    set_cached_segment(&cpu, SEG_GS, 0x23, 0x1, 3);     // ring 3 read-only data

    segment_invalidate_for_cpl(&cpu, 3);

    // Expected
    TEST_ASSERT(!cpu.seg[SEG_DS].valid);
    TEST_ASSERT(cpu.seg[SEG_ES].valid);
    TEST_ASSERT(!cpu.seg[SEG_FS].valid);
    TEST_ASSERT(cpu.seg[SEG_GS].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_ES].selector, 0x23);
    fixture_destroy();
}
TEST_CASE(invalidate_nulls_ring0_nonconforming_code) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);

    // Initial values
    set_cached_segment(&cpu, SEG_DS, 0x08, 0xB, 0);     // ring 0 readable code
    set_cached_segment(&cpu, SEG_ES, 0x2B, 0xB, 3);     // ring 3 readable code

    segment_invalidate_for_cpl(&cpu, 3);

    // Expected
    TEST_ASSERT(!cpu.seg[SEG_DS].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0);
    TEST_ASSERT(cpu.seg[SEG_ES].valid);
    fixture_destroy();
}
TEST_CASE(invalidate_keeps_conforming_code_of_any_dpl) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);

    for(u8 dpl=0; dpl<4; dpl++) {
        // Initial values: readable conforming code, with and without the accessed bit
        set_cached_segment(&cpu, SEG_DS, 0x18, 0xE, dpl);
        set_cached_segment(&cpu, SEG_GS, 0x18, 0xF, dpl);
        segment_invalidate_for_cpl(&cpu, 3);
        if(!cpu.seg[SEG_DS].valid || cpu.seg[SEG_DS].selector != 0x18) count_wrong++;
        if(!cpu.seg[SEG_GS].valid || cpu.seg[SEG_GS].selector != 0x18) count_wrong++;
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(invalidate_expand_down_data_is_not_conforming) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);

    // Initial values: type bit 2 of a data segment means expand-down
    set_cached_segment(&cpu, SEG_DS, 0x10, 0x7, 0);

    segment_invalidate_for_cpl(&cpu, 3);

    // Expected
    TEST_ASSERT(!cpu.seg[SEG_DS].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0);
    fixture_destroy();
}
TEST_CASE(invalidate_follows_dpl_against_new_cpl) {
    fixture_init(MEM_EXTENDED_BASE);
    u8 count_wrong = 0;
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);

    // Expected: kept only when DPL >= new CPL
    for(u8 new_cpl=0; new_cpl<4; new_cpl++) {
        for(u8 dpl=0; dpl<4; dpl++) {
            set_cached_segment(&cpu, SEG_DS, 0x10, 0x3, dpl);
            segment_invalidate_for_cpl(&cpu, new_cpl);
            bool kept = dpl >= new_cpl;
            if(cpu.seg[SEG_DS].valid != kept) count_wrong++;
            if(kept && cpu.seg[SEG_DS].selector != 0x10) count_wrong++;
            if(!kept && cpu.seg[SEG_DS].selector != 0) count_wrong++;
        }
    }
    TEST_ASSERT_EQ_U32(count_wrong, 0);
    fixture_destroy();
}
TEST_CASE(invalidate_leaves_null_registers_alone) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);

    // Initial values: a null selector with RPL bits, loaded earlier
    set_cached_segment(&cpu, SEG_DS, 0x0003, 0x3, 0);
    cpu.seg[SEG_DS].valid = false;

    segment_invalidate_for_cpl(&cpu, 3);

    // Expected
    TEST_ASSERT(!cpu.seg[SEG_DS].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_DS].selector, 0x0003);
    fixture_destroy();
}
TEST_CASE(invalidate_never_touches_cs_and_ss) {
    fixture_init(MEM_EXTENDED_BASE);
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);

    // Initial values: both would fail the rule
    set_cached_segment(&cpu, SEG_CS, 0x08, 0xB, 0);
    set_cached_segment(&cpu, SEG_SS, 0x10, 0x3, 0);

    segment_invalidate_for_cpl(&cpu, 3);

    // Expected
    TEST_ASSERT(cpu.seg[SEG_CS].valid);
    TEST_ASSERT(cpu.seg[SEG_SS].valid);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_CS].selector, 0x08);
    TEST_ASSERT_EQ_U32(cpu.seg[SEG_SS].selector, 0x10);
    fixture_destroy();
}
TEST_CASE(invalidated_register_faults_on_access) {
    fixture_init(MEM_EXTENDED_BASE);
    SegAccessArgs args = {.seg=SEG_DS, .offset=0x0100, .size=SIZE_BYTE, .access=ACCESS_READ};
    cpu_set_mode(&cpu, CPU_MODE_PROTECTED);
    set_cached_segment(&cpu, SEG_DS, 0x10, 0x3, 0);

    // The access works before the return
    RaisedException exc = exception_wrapper(segment_access_wrapper, (void *) &args);
    TEST_ASSERT(!exc.raised);

    segment_invalidate_for_cpl(&cpu, 3);
    exc = exception_wrapper(segment_access_wrapper, (void *) &args);

    // Expected
    TEST_ASSERT(exc.raised);
    TEST_ASSERT_EQ_U32(exc.vector, EXC_GP);
    TEST_ASSERT_EQ_U32(exc.error_code, 0);
    fixture_destroy();
}

TEST_MAIN_BEGIN("segment")
TEST_RUN(descriptor_parse_base_fragments_and_limit_granularity);
TEST_RUN(descriptor_parse_access_and_flag_bits);
TEST_RUN(descriptor_parse_expand_down_same_as_expand_up);
TEST_RUN(descriptor_parse_grub_gdt_entries);
TEST_RUN(descriptor_parse_writes_every_field);
TEST_RUN(descriptor_pack_is_inverse_of_parse);
TEST_RUN(descriptor_pack_uses_limit_raw);
TEST_RUN(descriptor_reserved_bit21_rejected);
TEST_RUN(system_type_codes_match_table_3_2);
TEST_RUN(system_descriptor_is_never_code_or_data);
TEST_RUN(code_data_type_bits_select_predicates);
TEST_RUN(present_bit_does_not_change_type_checks);
TEST_RUN(desc_type_name_distinct_for_defined_system_types);
TEST_RUN(gate_parse_32bit_gates);
TEST_RUN(gate_parse_call_gate_param_count);
TEST_RUN(gate_parse_16bit_gates_use_16bit_offset);
TEST_RUN(gate_parse_present_and_dpl);
TEST_RUN(gate_parse_task_gate_uses_selector_only);
TEST_RUN(gate_parse_writes_every_field);
TEST_RUN(table_limit_covers_last_byte_of_entry);
TEST_RUN(table_limit_ignores_rpl_bits);
TEST_RUN(table_limit_smallest_and_largest_gdt);
TEST_RUN(table_limit_ldt_selector_uses_ldtr);
TEST_RUN(table_limit_ldt_not_loaded_is_out_of_range);
TEST_RUN(descriptor_fetch_reads_entry_and_returns_its_address);
TEST_RUN(descriptor_fetch_ignores_rpl_bits);
TEST_RUN(descriptor_fetch_does_not_write_the_table);
TEST_RUN(descriptor_fetch_outside_limit_raises_callers_fault);
TEST_RUN(descriptor_fetch_ldt_selector_reads_from_ldt);
TEST_RUN(descriptor_fetch_ldt_not_loaded_raises_callers_fault);
TEST_RUN(set_accessed_sets_bit_0_of_access_byte);
TEST_RUN(set_accessed_leaves_neighbour_entries_alone);
TEST_RUN(set_accessed_keeps_bit_when_already_set);
TEST_RUN(expand_down_limit_range_with_b_bit);
TEST_RUN(null_selector_into_ss_faults_into_ds_defers);
TEST_RUN(real_mode_load_keeps_limit_and_rights);
TEST_RUN(accessed_bit_written_on_every_load);
TEST_RUN(ldtr_load_caches_selector_base_and_limit);
TEST_RUN(ldtr_load_scales_limit_by_granularity);
TEST_RUN(ldtr_load_null_selector_marks_ldtr_invalid);
TEST_RUN(ldtr_load_ldt_selector_raises_gp_selector);
TEST_RUN(ldtr_load_outside_gdt_limit_raises_gp_selector);
TEST_RUN(ldtr_load_other_types_raise_gp_selector);
TEST_RUN(ldtr_load_not_present_raises_np_selector);
TEST_RUN(ldtr_load_error_code_drops_rpl_bits);
TEST_RUN(ldtr_load_fault_keeps_old_ldtr);
TEST_RUN(ldtr_load_does_not_write_the_gdt);
TEST_RUN(ldtr_load_keeps_segment_registers);
TEST_RUN(ldtr_loaded_table_serves_ti_selectors);
TEST_RUN(set_tss_busy_sets_bit_1_of_access_byte);
TEST_RUN(set_tss_busy_false_clears_the_bit);
TEST_RUN(set_tss_busy_keeps_other_bits_of_the_entry);
TEST_RUN(set_tss_busy_leaves_neighbour_entries_alone);
TEST_RUN(set_tss_busy_same_state_keeps_the_byte);
TEST_RUN(tr_load_caches_selector_base_and_limit);
TEST_RUN(tr_load_marks_tss_busy_in_gdt_and_in_cache);
TEST_RUN(tr_load_accepts_16bit_tss);
TEST_RUN(tr_load_scales_limit_and_ignores_dpl);
TEST_RUN(tr_load_null_selector_raises_gp_0);
TEST_RUN(tr_load_ldt_selector_raises_gp_selector);
TEST_RUN(tr_load_outside_gdt_limit_raises_gp_selector);
TEST_RUN(tr_load_other_types_raise_gp_selector);
TEST_RUN(tr_load_busy_tss_raises_gp_selector);
TEST_RUN(tr_load_same_tss_twice_raises_gp_selector);
TEST_RUN(tr_load_not_present_raises_np_selector);
TEST_RUN(tr_load_error_code_drops_rpl_bits);
TEST_RUN(tr_load_fault_keeps_old_tr);
TEST_RUN(tr_load_keeps_ldtr_and_segment_registers);
TEST_RUN(invalidate_nulls_ring0_data_on_return_to_ring3);
TEST_RUN(invalidate_keeps_ring3_data);
TEST_RUN(invalidate_decides_each_register_alone);
TEST_RUN(invalidate_nulls_ring0_nonconforming_code);
TEST_RUN(invalidate_keeps_conforming_code_of_any_dpl);
TEST_RUN(invalidate_expand_down_data_is_not_conforming);
TEST_RUN(invalidate_follows_dpl_against_new_cpl);
TEST_RUN(invalidate_leaves_null_registers_alone);
TEST_RUN(invalidate_never_touches_cs_and_ss);
TEST_RUN(invalidated_register_faults_on_access);
TEST_MAIN_END()
