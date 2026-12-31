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
TEST_MAIN_END()
