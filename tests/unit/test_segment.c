/********************************************* Segmentation Tests *********************************************
 * @file test_segment.c
 * @author Lubrin, Clarence, U.
 * @details Segmentation tests: descriptor format, gate format, limit checking incl. expand-down,
 *          type codes, real-mode loads.
 */
#include "test.h"
#include "cpu/cpu.h"
#include "cpu/segment.h"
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
TEST_CASE(expand_down_limit_range_with_b_bit) {
    TEST_SKIP(M2);
}
TEST_CASE(null_selector_into_ss_faults_into_ds_defers) {
    TEST_SKIP(M2);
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
    TEST_SKIP(M2);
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
TEST_RUN(expand_down_limit_range_with_b_bit);
TEST_RUN(null_selector_into_ss_faults_into_ds_defers);
TEST_RUN(real_mode_load_keeps_limit_and_rights);
TEST_RUN(accessed_bit_written_on_every_load);
TEST_MAIN_END()
