/********************************************* Hard Disk Image Tests *********************************************
 * @file test_hdimage.c
 * @details The host file behind the hard disk. Attach and detach, the size floor, the default geometry
 *          of 63 sectors with the smallest head count that keeps 1024 cylinders, the clamp past that,
 *          and the geometry read from the first partition entry that makes sense.
 *
 * Every image is a sparse temporary file of zeroes, so a multi gigabyte case costs no disk space.
 */
#include "test.h"
#include "dev/hdimage.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static HDImage hd;
static char path[64];

/* a zero filled image of sectors sectors, not attached yet */
static void make_image(u64 sectors) {
    memset(&hd, 0, sizeof hd);
    strcpy(path, "/tmp/open386_hd_XXXXXX");
    int fd = mkstemp(path);
    if(ftruncate(fd, (off_t) (sectors * 512)) != 0) path[0] = '\0';
    close(fd);
}
static void remove_image(void) {
    hd_detach(&hd);
    if(path[0]) remove(path);
    path[0] = '\0';
}
/* write bytes into the image file at offset */
static void poke_image(u32 offset, const u8 *bytes, u32 n) {
    FILE *f = fopen(path, "r+b");
    fseek(f, (long) offset, SEEK_SET);
    fwrite(bytes, 1, n, f);
    fclose(f);
}
/* the 55h AAh that marks sector 0 as holding a partition table */
static void sign_table(void) {
    u8 mark[2] = {0x55, 0xAA};
    poke_image(510, mark, 2);
}
/* one partition entry, only the fields the geometry is read from */
static void put_entry(u8 slot, u8 type, u8 end_head, u8 end_sector, u32 start, u32 count) {
    u8 e[16] = {0};
    e[4] = type;
    e[5] = end_head;
    e[6] = end_sector;
    for(u8 i=0; i<4; i++) {
        e[8 + i]  = (u8) (start >> (i * 8));
        e[12 + i] = (u8) (count >> (i * 8));
    }
    poke_image(0x1BE + slot * 16, e, 16);
}
/* an entry that ends on a cylinder of heads heads and 63 sectors, starting on the second track */
static void put_good_entry(u8 slot, u8 heads) {
    put_entry(slot, 0x06, heads - 1, 63, 63, (u32) heads * 63 * 10 - 63);
}

TEST_CASE(attach_gives_a_small_image_16_heads) {
    make_image(65536);                              // 32 MiB
    TEST_ASSERT_EQ_U32(hd_attach(&hd, path), 0);

    // Expected
    TEST_ASSERT(hd.present);
    TEST_ASSERT(!hd.write_protected);
    TEST_ASSERT_EQ_U32(hd.cylinders, 65);
    TEST_ASSERT_EQ_U32(hd.heads, 16);
    TEST_ASSERT_EQ_U32(hd.sectors, 63);
    remove_image();
}
TEST_CASE(attach_leaves_out_a_ragged_tail) {
    make_image(65536);                              // 65 cylinders and 16 sectors more
    hd_attach(&hd, path);
    TEST_ASSERT_EQ_U32(hd.total_sectors, 65 * 16 * 63);
    remove_image();
}
TEST_CASE(attach_raises_heads_to_keep_1024_cylinders) {
    // Initial values: image sectors, expected heads, expected cylinders
    u32 sizes[5][3] = {
        {1024 * 16 * 63,        16, 1024},          // the most 16 heads can hold
        {1024 * 16 * 63 + 2016, 32,  513},          // one cylinder more
        {1024 * 32 * 63 + 4032, 64,  513},
        {4194304,              128,  520},          // 2 GiB
        {1024 * 128 * 63 + 16065, 255, 515},
    };

    u32 count_wrong = 0;
    for(u8 i=0; i<5; i++) {
        make_image(sizes[i][0]);
        hd_attach(&hd, path);
        if(hd.heads != sizes[i][1] || hd.cylinders != sizes[i][2] || hd.sectors != 63)
            count_wrong++;
        remove_image();
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(attach_clamps_an_image_past_chs) {
    make_image(18874368);                           // 9 GiB
    TEST_ASSERT_EQ_U32(hd_attach(&hd, path), 0);

    // Expected: the rest of the image is out of reach
    TEST_ASSERT_EQ_U32(hd.cylinders, 1024);
    TEST_ASSERT_EQ_U32(hd.heads, 255);
    TEST_ASSERT_EQ_U32(hd.sectors, 63);
    TEST_ASSERT_EQ_U32(hd.total_sectors, 1024 * 255 * 63);
    remove_image();
}
TEST_CASE(attach_refuses_an_image_under_1008_sectors) {
    make_image(1007);
    TEST_ASSERT_EQ_U32((u32) hd_attach(&hd, path), (u32) -2);
    TEST_ASSERT(!hd.present);
    TEST_ASSERT(hd.image == NULL);
    remove_image();

    make_image(1008);                               // exactly one cylinder
    TEST_ASSERT_EQ_U32(hd_attach(&hd, path), 0);
    TEST_ASSERT_EQ_U32(hd.cylinders, 1);
    remove_image();

    make_image(0);
    TEST_ASSERT_EQ_U32((u32) hd_attach(&hd, path), (u32) -2);
    remove_image();
}
TEST_CASE(attach_fails_for_a_missing_file) {
    memset(&hd, 0, sizeof hd);
    TEST_ASSERT_EQ_U32((u32) hd_attach(&hd, "/tmp/open386_hd_no_such_file"), (u32) -1);
    TEST_ASSERT(!hd.present);
}
TEST_CASE(attach_reads_the_geometry_of_the_table) {
    make_image(65536);
    sign_table();
    put_good_entry(0, 32);
    hd_attach(&hd, path);

    // Expected: heads and sectors from the entry, cylinders from the size of the image
    TEST_ASSERT_EQ_U32(hd.heads, 32);
    TEST_ASSERT_EQ_U32(hd.sectors, 63);
    TEST_ASSERT_EQ_U32(hd.cylinders, 65536 / (32 * 63));
    remove_image();
}
TEST_CASE(attach_reads_a_track_shorter_than_63) {
    make_image(65536);
    sign_table();
    put_entry(0, 0x06, 3, 17, 17, 4 * 17 * 100 - 17);   // 4 heads and 17 sectors
    hd_attach(&hd, path);
    TEST_ASSERT_EQ_U32(hd.heads, 4);
    TEST_ASSERT_EQ_U32(hd.sectors, 17);
    TEST_ASSERT_EQ_U32(hd.cylinders, 65536 / (4 * 17));
    remove_image();
}
TEST_CASE(attach_takes_only_six_bits_of_the_end_sector) {
    make_image(65536);
    sign_table();
    put_entry(0, 0x06, 31, 0xC0 | 63, 63, 32 * 63 * 10 - 63);   // the top two bits belong to the cylinder
    hd_attach(&hd, path);
    TEST_ASSERT_EQ_U32(hd.heads, 32);
    TEST_ASSERT_EQ_U32(hd.sectors, 63);
    remove_image();
}
TEST_CASE(attach_ignores_a_table_without_its_signature) {
    make_image(65536);
    put_good_entry(0, 32);                          // no 55h AAh
    hd_attach(&hd, path);
    TEST_ASSERT_EQ_U32(hd.heads, 16);
    remove_image();
}
TEST_CASE(attach_skips_an_entry_that_makes_no_sense) {
    // Initial values: type, end head, end sector, start, count
    u32 bad[6][5] = {
        {0x00, 31, 63, 63, 32 * 63 * 10 - 63},      // empty type
        {0x06, 31, 63, 63, 0},                      // no sectors
        {0x06, 31,  0, 63, 32 * 63 * 10 - 63},      // sector 0 does not exist
        {0x06,  0, 63, 63, 63 * 10 - 63},           // one head
        {0x06, 255, 63, 63, 256 * 63 * 2 - 63},     // 256 heads
        {0x06, 31, 63, 63, 32 * 63 * 10},           // does not end on a cylinder
    };

    u32 count_wrong = 0;
    for(u8 i=0; i<6; i++) {
        make_image(65536);
        sign_table();
        put_entry(0, (u8) bad[i][0], (u8) bad[i][1], (u8) bad[i][2], bad[i][3], bad[i][4]);
        hd_attach(&hd, path);
        if(hd.heads != 16 || hd.sectors != 63)      // the default geometry
            count_wrong++;
        remove_image();
    }

    // Expected
    TEST_ASSERT_EQ_U32(count_wrong, 0);
}
TEST_CASE(attach_skips_an_entry_larger_than_the_image) {
    make_image(2016);                               // two default cylinders
    sign_table();
    put_good_entry(0, 255);                         // one cylinder of 255 heads does not fit
    hd_attach(&hd, path);
    TEST_ASSERT_EQ_U32(hd.heads, 16);
    TEST_ASSERT_EQ_U32(hd.cylinders, 2);
    remove_image();
}
TEST_CASE(attach_uses_the_first_entry_that_passes) {
    make_image(65536);
    sign_table();
    put_entry(0, 0x06, 31, 63, 63, 32 * 63 * 10);   // does not end on a cylinder
    put_good_entry(1, 64);
    put_good_entry(2, 32);
    hd_attach(&hd, path);
    TEST_ASSERT_EQ_U32(hd.heads, 64);               // the second, not the third
    remove_image();
}
TEST_CASE(attach_clamps_the_cylinders_of_a_table_too) {
    make_image(4194304);                            // 2 GiB with a 16 head table is 4161 cylinders
    sign_table();
    put_good_entry(0, 16);
    hd_attach(&hd, path);
    TEST_ASSERT_EQ_U32(hd.heads, 16);               // the table is kept, DOS still reads it
    TEST_ASSERT_EQ_U32(hd.cylinders, 1024);
    TEST_ASSERT_EQ_U32(hd.total_sectors, 1024 * 16 * 63);
    remove_image();
}
TEST_CASE(detach_closes_and_clears) {
    make_image(65536);
    hd_attach(&hd, path);
    hd_detach(&hd);
    TEST_ASSERT(!hd.present);
    TEST_ASSERT(hd.image == NULL);
    hd_detach(&hd);                                 // a second time is harmless
    TEST_ASSERT(!hd.present);
    remove_image();
}
TEST_CASE(attach_replaces_the_image_before_it) {
    // Initial values
    make_image(65536);
    hd_attach(&hd, path);
    char first[64];
    strcpy(first, path);
    HDImage kept = hd;
    make_image(4194304);
    hd = kept;                                      // make_image cleared it

    TEST_ASSERT_EQ_U32(hd_attach(&hd, path), 0);

    // Expected: the geometry of the second image
    TEST_ASSERT_EQ_U32(hd.heads, 128);
    TEST_ASSERT_EQ_U32(hd.cylinders, 520);
    remove(first);
    remove_image();
}
TEST_CASE(a_failed_attach_leaves_no_disk) {
    make_image(65536);
    hd_attach(&hd, path);
    char first[64];
    strcpy(first, path);
    TEST_ASSERT_EQ_U32((u32) hd_attach(&hd, "/tmp/open386_hd_no_such_file"), (u32) -1);
    TEST_ASSERT(!hd.present);                       // the old image was let go first
    TEST_ASSERT(hd.image == NULL);
    remove(first);
    path[0] = '\0';
}
/* a sector whose bytes depend on seed and their offset, so a misplaced sector shows */
static void fill_sector(u8 *sector, u8 seed) {
    for(u32 i=0; i<512; i++)
        sector[i] = (u8) (seed + i);
}
/* true if sector lba of the host file holds the bytes fill_sector makes from seed */
static bool file_holds(u32 lba, u8 seed) {
    u8 sector[512], want[512];
    fill_sector(want, seed);
    FILE *f = fopen(path, "rb");
    fseek(f, (long) lba * 512, SEEK_SET);
    size_t n = fread(sector, 1, 512, f);
    fclose(f);
    return n == 512 && memcmp(sector, want, 512) == 0;
}
TEST_CASE(read_returns_the_sector_at_the_lba) {
    // Initial values
    make_image(65536);
    u8 sector[512], got[512];
    fill_sector(sector, 0x40);
    poke_image(5 * 512, sector, 512);
    hd_attach(&hd, path);

    // Expected
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 5, 1, got), HD_OK);
    TEST_ASSERT(memcmp(got, sector, 512) == 0);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 4, 1, got), HD_OK);
    TEST_ASSERT_EQ_U32(got[0] | got[511], 0x00);    // the sector before is still zeroes
    remove_image();
}
TEST_CASE(read_moves_a_run_of_sectors) {
    make_image(65536);
    u8 sector[512], got[3 * 512];
    for(u8 i=0; i<3; i++) {
        fill_sector(sector, 0x10 * (i + 1));
        poke_image((100 + i) * 512, sector, 512);
    }
    hd_attach(&hd, path);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 100, 3, got), HD_OK);
    TEST_ASSERT_EQ_U32(got[0], 0x10);
    TEST_ASSERT_EQ_U32(got[512], 0x20);
    TEST_ASSERT_EQ_U32(got[1024], 0x30);
    remove_image();
}
TEST_CASE(write_reaches_the_host_file) {
    make_image(65536);
    hd_attach(&hd, path);
    u8 sector[512];
    fill_sector(sector, 0x77);
    TEST_ASSERT_EQ_U32(hd_write_sectors(&hd, 9, 1, sector), HD_OK);

    // Expected: flushed, so another reader of the file sees it already
    TEST_ASSERT(file_holds(9, 0x77));
    remove_image();
}
TEST_CASE(write_then_read_gives_the_same_bytes) {
    make_image(65536);
    hd_attach(&hd, path);
    u8 sector[512], got[512];
    fill_sector(sector, 0x99);
    hd_write_sectors(&hd, 1234, 1, sector);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 1234, 1, got), HD_OK);
    TEST_ASSERT(memcmp(got, sector, 512) == 0);
    remove_image();
}
TEST_CASE(a_run_past_the_last_sector_is_refused) {
    // Initial values
    make_image(65536);                              // the bound is the file, not the 65520 sectors CHS reaches
    hd_attach(&hd, path);
    u8 two[2 * 512] = {0};
    u32 last = (u32) hd.image_sectors - 1;

    // Expected
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, last, 1, two), HD_OK);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, last, 2, two), HD_BAD_ADDRESS);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, last + 1, 1, two), HD_BAD_ADDRESS);
    TEST_ASSERT_EQ_U32(hd_write_sectors(&hd, last, 2, two), HD_BAD_ADDRESS);
    TEST_ASSERT_EQ_U32(hd_write_sectors(&hd, last + 1, 1, two), HD_BAD_ADDRESS);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 0xFFFFFFFF, 2, two), HD_BAD_ADDRESS); // the sum does not wrap
    remove_image();
}
TEST_CASE(a_count_of_zero_succeeds_and_moves_nothing) {
    make_image(65536);
    hd_attach(&hd, path);
    u8 sector[512];
    memset(sector, 0xEE, 512);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 0, 0, sector), HD_OK);
    TEST_ASSERT_EQ_U32(sector[0], 0xEE);
    TEST_ASSERT_EQ_U32(hd_write_sectors(&hd, 0, 0, sector), HD_OK);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 0, 1, sector), HD_OK);
    TEST_ASSERT_EQ_U32(sector[0], 0x00);
    remove_image();
}
TEST_CASE(access_without_an_image_reports_no_disk) {
    memset(&hd, 0, sizeof hd);
    u8 sector[512] = {0};
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 0, 1, sector), HD_NO_DISK);
    TEST_ASSERT_EQ_U32(hd_write_sectors(&hd, 0, 1, sector), HD_NO_DISK);
}
TEST_CASE(write_refuses_a_protected_image) {
    make_image(65536);
    hd_attach(&hd, path);
    hd.write_protected = true;                      // as attach leaves it when the file opens for reading only
    u8 sector[512], got[512];
    fill_sector(sector, 0x55);
    TEST_ASSERT_EQ_U32(hd_write_sectors(&hd, 3, 1, sector), HD_PROTECTED);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 3, 1, got), HD_OK);     // reading still works
    TEST_ASSERT_EQ_U32(got[0] | got[511], 0x00);
    remove_image();
}
TEST_CASE(sectors_past_4_gib_are_their_own) {
    // Initial values
    make_image(10000000);                           // 4.7 GiB, sparse
    hd_attach(&hd, path);
    u8 sector[512], got[512];
    fill_sector(sector, 0xA0);
    u32 lba = 9000000;                              // byte offset 4608000000, past 32 bits

    TEST_ASSERT_EQ_U32(hd_write_sectors(&hd, lba, 1, sector), HD_OK);

    // Expected: a 32 bit offset would have landed 8388608 sectors lower
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, lba, 1, got), HD_OK);
    TEST_ASSERT(memcmp(got, sector, 512) == 0);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, lba - 8388608, 1, got), HD_OK);
    TEST_ASSERT_EQ_U32(got[0] | got[511], 0x00);
    remove_image();
}
TEST_CASE(attach_keeps_the_size_of_the_whole_file) {
    make_image(65536);
    hd_attach(&hd, path);
    TEST_ASSERT_EQ_U32((u32) hd.image_sectors, 65536);
    TEST_ASSERT_EQ_U32(hd.total_sectors, 65520);    // CHS still stops at the last whole cylinder
    remove_image();
}
TEST_CASE(attach_drops_half_a_sector_at_the_end) {
    make_image(65536);
    FILE *f = fopen(path, "ab");
    fputc(0x00, f);                                 // one byte more than 65536 sectors
    fclose(f);
    hd_attach(&hd, path);
    TEST_ASSERT_EQ_U32((u32) hd.image_sectors, 65536);
    remove_image();
}
TEST_CASE(the_tail_past_the_last_cylinder_is_in_reach) {
    make_image(65536);
    hd_attach(&hd, path);
    u8 sector[512], got[512];
    fill_sector(sector, 0x3C);
    TEST_ASSERT_EQ_U32(hd_write_sectors(&hd, 65530, 1, sector), HD_OK);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 65530, 1, got), HD_OK);
    TEST_ASSERT(memcmp(got, sector, 512) == 0);
    TEST_ASSERT(file_holds(65530, 0x3C));
    remove_image();
}
TEST_CASE(sectors_past_the_chs_limit_are_in_reach) {
    // Initial values
    make_image(20000000);                           // 9.5 GiB, CHS stops at 16450560 sectors
    hd_attach(&hd, path);
    u8 sector[512], got[512];
    fill_sector(sector, 0xD2);

    // Expected
    TEST_ASSERT_EQ_U32(hd.total_sectors, 1024 * 255 * 63);
    TEST_ASSERT_EQ_U32((u32) hd.image_sectors, 20000000);
    TEST_ASSERT_EQ_U32(hd_write_sectors(&hd, 19999999, 1, sector), HD_OK);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 19999999, 1, got), HD_OK);
    TEST_ASSERT(memcmp(got, sector, 512) == 0);
    TEST_ASSERT_EQ_U32(hd_read_sectors(&hd, 20000000, 1, got), HD_BAD_ADDRESS);
    remove_image();
}

TEST_MAIN_BEGIN("hard disk image")
    TEST_RUN(attach_gives_a_small_image_16_heads);
    TEST_RUN(attach_leaves_out_a_ragged_tail);
    TEST_RUN(attach_raises_heads_to_keep_1024_cylinders);
    TEST_RUN(attach_clamps_an_image_past_chs);
    TEST_RUN(attach_refuses_an_image_under_1008_sectors);
    TEST_RUN(attach_fails_for_a_missing_file);
    TEST_RUN(attach_reads_the_geometry_of_the_table);
    TEST_RUN(attach_reads_a_track_shorter_than_63);
    TEST_RUN(attach_takes_only_six_bits_of_the_end_sector);
    TEST_RUN(attach_ignores_a_table_without_its_signature);
    TEST_RUN(attach_skips_an_entry_that_makes_no_sense);
    TEST_RUN(attach_skips_an_entry_larger_than_the_image);
    TEST_RUN(attach_uses_the_first_entry_that_passes);
    TEST_RUN(attach_clamps_the_cylinders_of_a_table_too);
    TEST_RUN(detach_closes_and_clears);
    TEST_RUN(attach_replaces_the_image_before_it);
    TEST_RUN(a_failed_attach_leaves_no_disk);
    TEST_RUN(read_returns_the_sector_at_the_lba);
    TEST_RUN(read_moves_a_run_of_sectors);
    TEST_RUN(write_reaches_the_host_file);
    TEST_RUN(write_then_read_gives_the_same_bytes);
    TEST_RUN(a_run_past_the_last_sector_is_refused);
    TEST_RUN(a_count_of_zero_succeeds_and_moves_nothing);
    TEST_RUN(access_without_an_image_reports_no_disk);
    TEST_RUN(write_refuses_a_protected_image);
    TEST_RUN(sectors_past_4_gib_are_their_own);
    TEST_RUN(attach_keeps_the_size_of_the_whole_file);
    TEST_RUN(attach_drops_half_a_sector_at_the_end);
    TEST_RUN(the_tail_past_the_last_cylinder_is_in_reach);
    TEST_RUN(sectors_past_the_chs_limit_are_in_reach);
TEST_MAIN_END()
