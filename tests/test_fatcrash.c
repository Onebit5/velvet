// SPDX-License-Identifier: GPL-2.0-only
/*
 * tests/test_fatcrash.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * pulling the plug on fat, over and over, and seeing what the next
 * mount leaves.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>

void panic(const char *fmt, ...)
{
    printf("PANIC: ");
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n");
    exit(1);
}

#include <velvet/fat32.h>

static int s_i_failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); s_i_failures++; } \
} while (0)

/*
 * a small volume, formatted here: 4000 clusters of one sector each, two
 * tables of 32 sectors. too few clusters for what the specification
 * calls fat32, which the driver does not ask, and few enough that every
 * stopping point is a fresh volume in a moment
 */
#define SECTORS         4096
#define RESERVED        32
#define TABLE_SECTORS   32
#define IMAGE_BYTES     ((size_t)SECTORS * 512)

static uint8_t *s_p_image;
static long s_i_writes_left;
static long s_i_writes_done;

static bool img_read(void *ctx, uint64_t u_lba, uint32_t u_count,
                     void *p_buf)
{
    (void)ctx;
    if ((u_lba + u_count) * 512 > IMAGE_BYTES) {
        return false;
    }
    memcpy(p_buf, s_p_image + u_lba * 512, (size_t)u_count * 512);
    return true;
}

static bool img_write(void *ctx, uint64_t u_lba, uint32_t u_count,
                      const void *p_buf)
{
    (void)ctx;
    if ((u_lba + u_count) * 512 > IMAGE_BYTES) {
        return false;
    }
    if (s_i_writes_left == 0) {
        return false;           /* the power went */
    }
    if (s_i_writes_left > 0) {
        s_i_writes_left--;
    }
    s_i_writes_done++;
    memcpy(s_p_image + u_lba * 512, p_buf, (size_t)u_count * 512);
    return true;
}

static void put16(uint8_t *p, uint16_t u_v)
{
    p[0] = (uint8_t)u_v;
    p[1] = (uint8_t)(u_v >> 8);
}

static void put32(uint8_t *p, uint32_t u_v)
{
    for (int i_at = 0; i_at < 4; i_at++) {
        p[i_at] = (uint8_t)(u_v >> (i_at * 8));
    }
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
           | (uint32_t)p[3] << 24;
}

/* entry n of the first table, as the disk has it */
static uint32_t table(uint32_t u_n)
{
    return get32(s_p_image + RESERVED * 512 + u_n * 4) & 0x0fffffff;
}

static void set_table(uint32_t u_n, uint32_t u_value)
{
    for (int i_copy = 0; i_copy < 2; i_copy++) {
        put32(s_p_image + (RESERVED + i_copy * TABLE_SECTORS) * 512 + u_n * 4,
              u_value);
    }
}

static void format(void)
{
    memset(s_p_image, 0, IMAGE_BYTES);
    uint8_t *b = s_p_image;
    b[0] = 0xeb; b[1] = 0x58; b[2] = 0x90;
    memcpy(b + 3, "VELVET  ", 8);
    put16(b + 11, 512);
    b[13] = 1;
    put16(b + 14, RESERVED);
    b[16] = 2;
    b[21] = 0xf8;
    put32(b + 32, SECTORS);
    put32(b + 36, TABLE_SECTORS);
    put32(b + 44, 2);
    put16(b + 48, 1);
    put16(b + 50, 6);
    b[64] = 0x80;
    b[66] = 0x29;
    memcpy(b + 71, "CRASH      ", 11);
    memcpy(b + 82, "FAT32   ", 8);
    b[510] = 0x55; b[511] = 0xaa;
    set_table(0, 0x0ffffff8);
    set_table(1, 0x0fffffff);
    set_table(2, 0x0fffffff);
}

static bool mount_it(struct fat32 *p_fs, uint8_t **pp_map)
{
    if (!fat32_mount(p_fs, img_read, img_write, NULL)) {
        return false;
    }
    *pp_map = malloc(fat32_map_bytes(p_fs));
    return *pp_map != NULL;
}



/*
 * what a machine does to a volume: files appear and grow, a directory
 * grows past its first cluster, one file is renamed into it and another
 * goes, a directory is made and removed, a file is cut short and another
 * cut to nothing, and two lose their names while something holds them,
 * the older let go of, the newer still held when the work stops, as the
 * machine does. each of those has an order that leaves only clusters no
 * name reaches, and an order that leaves a name on clusters the table
 * calls free
 */
static void do_work(struct fat32 *p_fs)
{
    static char s_arr_lump[6000];
    struct fat32_file f;
    for (size_t sz_at = 0; sz_at < sizeof s_arr_lump; sz_at++) {
        s_arr_lump[sz_at] = (char)(sz_at & 0xff);
    }

    if (fat32_create(p_fs, "one.txt", &f)) {
        fat32_write(p_fs, &f, 0, s_arr_lump, sizeof s_arr_lump);
    }
    fat32_mkdir(p_fs, "sub");

    /*
     * clusters given back holding what a file held, for the directory to
     * grow into: a cluster off the free list is not blank, and what it
     * holds read as names is names on clusters that are no one's
     */
    static char s_arr_was[6000];
    memset(s_arr_was, 'A', sizeof s_arr_was);
    if (fat32_create(p_fs, "was.txt", &f)) {
        fat32_write(p_fs, &f, 0, s_arr_was, sizeof s_arr_was);
    }
    fat32_unlink(p_fs, "was.txt");
    for (int i_at = 0; i_at < 5; i_at++) {
        char arr_name[64];
        snprintf(arr_name, sizeof arr_name, "sub/a file with a long name %d",
                 i_at);
        if (fat32_create(p_fs, arr_name, &f)) {
            fat32_write(p_fs, &f, 0, s_arr_lump, 700);
        }
    }
    fat32_rename(p_fs, "one.txt", "sub/moved.txt");
    fat32_unlink(p_fs, "sub/a file with a long name 1");
    fat32_mkdir(p_fs, "gone");
    fat32_rmdir(p_fs, "gone");

    if (fat32_create(p_fs, "cut.txt", &f)) {
        fat32_write(p_fs, &f, 0, s_arr_lump, sizeof s_arr_lump);
        fat32_truncate(p_fs, &f, 100);
    }
    if (fat32_create(p_fs, "empty.txt", &f)) {
        fat32_write(p_fs, &f, 0, s_arr_lump, 3000);
        fat32_truncate(p_fs, &f, 0);
    }

    struct fat32_file held, kept;
    memset(&held, 0, sizeof held);
    memset(&kept, 0, sizeof kept);
    if (fat32_create(p_fs, "held.txt", &held)) {
        fat32_write(p_fs, &held, 0, s_arr_lump, sizeof s_arr_lump);
    }
    if (fat32_create(p_fs, "kept.txt", &kept)) {
        fat32_write(p_fs, &kept, 0, s_arr_lump, 3000);
    }
    fat32_unlink_keep(p_fs, "held.txt");
    fat32_unlink_keep(p_fs, "kept.txt");
    fat32_free_chain(p_fs, held.first_cluster);
}



/*
 * what the volume says, read here rather than by the driver: every name
 * reaches clusters the table calls in use, and every cluster in use is
 * reached by a name. one reached twice is a rename stopped between
 * writing the new name and striking the old, which fat cannot do as one
 * write, and is the file under both names, not a cluster lost
 */
static uint8_t s_arr_reached[SECTORS];

static const char *survey_tree(struct fat32 *p_fs, uint32_t u_dir,
                               const char *str_path)
{
    static char s_arr_why[256];
    struct fat32_file f;
    for (size_t sz_at = 0; fat32_readdir(p_fs, u_dir, sz_at, &f); sz_at++) {
        if (f.first_cluster == 1 || f.first_cluster >= 4002) {
            snprintf(s_arr_why, sizeof s_arr_why, "%s/%s names cluster %u, "
                     "which is no cluster", str_path, f.name,
                     f.first_cluster);
            return s_arr_why;
        }
        for (uint32_t u_at = f.first_cluster; u_at >= 2 && u_at < 4002;
             u_at = table(u_at)) {
            if (table(u_at) == 0) {
                snprintf(s_arr_why, sizeof s_arr_why, "%s/%s names cluster "
                         "%u, which the table calls free", str_path, f.name,
                         u_at);
                return s_arr_why;
            }
            if (s_arr_reached[u_at]) {
                break;
            }
            s_arr_reached[u_at] = 1;
        }
        if (f.is_dir && f.first_cluster >= 2) {
            char arr_below[192];
            snprintf(arr_below, sizeof arr_below, "%s/%s", str_path, f.name);
            const char *str_why = survey_tree(p_fs, f.first_cluster,
                                              arr_below);
            if (str_why != NULL) {
                return str_why;
            }
        }
    }
    return NULL;
}

static const char *survey_volume(struct fat32 *p_fs)
{
    static char s_arr_why[256];
    memset(s_arr_reached, 0, sizeof s_arr_reached);
    for (uint32_t u_at = 2; u_at >= 2 && u_at < 4002; u_at = table(u_at)) {
        s_arr_reached[u_at] = 1;
    }
    const char *str_why = survey_tree(p_fs, 2, "");
    if (str_why != NULL) {
        return str_why;
    }
    uint32_t u_lost = 0;
    for (uint32_t u_at = 2; u_at < 4002; u_at++) {
        u_lost += (table(u_at) != 0 && table(u_at) != 0x0ffffff7
                   && !s_arr_reached[u_at]) ? 1 : 0;
    }
    if (u_lost != 0) {
        snprintf(s_arr_why, sizeof s_arr_why, "%u clusters in use that no "
                 "name reaches", u_lost);
        return s_arr_why;
    }
    return NULL;
}

/* the work stopped after so many writes, and the next mount's sweep */
static const char *survey(long i_stop_after)
{
    static char s_arr_why[256];
    struct fat32 fs;
    uint8_t *p_map = NULL;

    format();
    s_i_writes_left = i_stop_after;
    s_i_writes_done = 0;
    if (mount_it(&fs, &p_map) && fat32_start(&fs, p_map, 0) >= 0) {
        do_work(&fs);
    }
    free(p_map);
    p_map = NULL;

    /* the power comes back, and every write from here is the next boot's */
    s_i_writes_left = -1;
    const char *str_why = NULL;
    if (!mount_it(&fs, &p_map)) {
        str_why = "the next boot could not mount it";
    } else if (fat32_start(&fs, p_map, fat32_map_bytes(&fs)) < 0) {
        str_why = "the next boot could not sweep it";
    } else {
        str_why = survey_volume(&fs);
        if (str_why == NULL && !fat32_stop(&fs)) {
            str_why = "the next boot could not put it away";
        }
        if (str_why == NULL && (table(1) & 0x08000000) == 0) {
            str_why = "and put away, it is still marked in use";
        }
    }
    free(p_map);
    p_map = NULL;
    if (str_why != NULL) {
        snprintf(s_arr_why, sizeof s_arr_why, "%s", str_why);
        return s_arr_why;
    }
    return NULL;
}

int main(void)
{
    const char *str_why;
    s_p_image = malloc(IMAGE_BYTES);
    if (s_p_image == NULL) {
        printf("FAIL: cannot allocate an image\n");
        return 1;
    }

    /* the marks, and a sweep that frees what it should and nothing else */
    struct fat32 fs;
    uint8_t *p_map = NULL;
    format();
    s_i_writes_left = -1;
    CHECK(mount_it(&fs, &p_map) && fat32_start(&fs, NULL, 0) == 0,
          "a volume put away is started with no sweep, so needs no map");
    CHECK((table(1) & 0x08000000) == 0 && (s_p_image[0x41] & 1) == 1,
          "and says it is in use in both places");
    CHECK(fat32_stop(&fs) && (table(1) & 0x08000000) != 0
          && (s_p_image[0x41] & 1) == 0 && table(1) == 0x0fffffff,
          "and says it was put away in both, the end mark as it was");
    free(p_map);
    p_map = NULL;

    struct fat32_file f;
    CHECK(mount_it(&fs, &p_map) && fat32_start(&fs, p_map, 0) == 0
          && fat32_create(&fs, "named.txt", &f)
          && fat32_write(&fs, &f, 0, "named", 5) == 5,
          "a file is made");
    uint32_t u_named = f.first_cluster;
    set_table(100, 0x0fffffff);
    set_table(101, 102);
    set_table(102, 0x0fffffff);
    set_table(200, 0x0ffffff7);
    free(p_map);
    p_map = NULL;
    CHECK(mount_it(&fs, &p_map)
          && fat32_start(&fs, p_map, fat32_map_bytes(&fs)) == 3,
          "a volume left in use has the three clusters no name reaches "
          "freed");
    CHECK(table(100) == 0 && table(101) == 0 && table(102) == 0
          && table(200) == 0x0ffffff7 && table(u_named) != 0
          && table(2) != 0,
          "and not a bad one, the root or a named file's");
    str_why = survey_volume(&fs);
    CHECK(fat32_stop(&fs) && str_why == NULL,
          str_why != NULL ? str_why : "and it is whole, and put away");
    free(p_map);
    p_map = NULL;

    /* the boot sector alone saying so is a volume left in use too */
    set_table(400, 0x0fffffff);
    s_p_image[0x41] |= 1;
    CHECK(mount_it(&fs, &p_map)
          && fat32_start(&fs, p_map, fat32_map_bytes(&fs)) == 1
          && table(400) == 0 && fat32_stop(&fs),
          "one only the boot sector says is in use is swept as well");
    free(p_map);
    p_map = NULL;

    set_table(300, 0x0fffffff);
    CHECK(mount_it(&fs, &p_map) && fat32_start(&fs, p_map, 0) == 0
          && table(300) != 0,
          "a volume put away is not swept");
    free(p_map);
    p_map = NULL;
    CHECK(mount_it(&fs, &p_map) && fat32_start(&fs, NULL, 0) == -1
          && table(300) != 0,
          "one left in use with no map to sweep it by frees nothing");
    CHECK(fat32_stop(&fs) && (table(1) & 0x08000000) == 0,
          "and stays marked in use when it is put away, for the next mount");
    free(p_map);
    p_map = NULL;

    /* a directory whose chain loops: the sweep stops, frees nothing */
    CHECK(mount_it(&fs, &p_map)
          && fat32_start(&fs, p_map, fat32_map_bytes(&fs)) == 1
          && table(300) == 0 && fat32_mkdir(&fs, "loop"),
          "the next mount sweeps it, and a directory is made");
    struct fat32_file loop;
    bool b_loop = fat32_lookup(&fs, "loop", &loop);
    free(p_map);
    p_map = NULL;

    /*
     * its one cluster full of struck names, so a walk of it goes on to
     * the next, which is itself
     */
    set_table(300, 0x0fffffff);
    if (b_loop) {
        set_table(loop.first_cluster, loop.first_cluster);
        uint8_t *p_at = s_p_image + (RESERVED + 2 * TABLE_SECTORS
                                     + loop.first_cluster - 2) * 512;
        for (size_t sz_off = 64; sz_off < 512; sz_off += 32) {
            p_at[sz_off] = 0xe5;
        }
    }
    CHECK(b_loop && mount_it(&fs, &p_map)
          && fat32_start(&fs, p_map, fat32_map_bytes(&fs)) == -1
          && table(300) != 0,
          "a directory whose chain loops stops the sweep, and nothing is "
          "freed on that guess");
    free(p_map);
    p_map = NULL;

    /*
     * then the work, uninterrupted, to count its writes and be sure it
     * is sound, and stopped after every one of them
     */
    str_why = survey(-1);
    CHECK(str_why == NULL, str_why != NULL ? str_why
                                           : "an uninterrupted run is whole");
    long i_total = s_i_writes_done;
    CHECK(i_total > 50, "the work takes a useful number of writes");

    long i_bad = 0;
    long i_first_bad = -1;
    static char s_arr_first_why[256];
    for (long i_n = 0; i_n <= i_total; i_n++) {
        str_why = survey(i_n);
        if (str_why != NULL) {
            if (i_first_bad < 0) {
                i_first_bad = i_n;
                snprintf(s_arr_first_why, sizeof s_arr_first_why, "%s",
                         str_why);
            }
            i_bad++;
        }
    }
    if (i_bad > 0) {
        printf("FAIL: %ld of %ld stopping points left a volume the next "
               "mount did not make whole\n", i_bad, i_total + 1);
        printf("      the first is after %ld write(s): %s\n", i_first_bad,
               s_arr_first_why);
        s_i_failures++;
    } else {
        printf("  %ld stopping points, and the next mount left a whole "
               "volume at each\n", i_total + 1);
    }

    free(s_p_image);
    if (s_i_failures == 0) {
        printf("all good\n");
    }
    return s_i_failures == 0 ? 0 : 1;
}
