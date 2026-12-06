// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/fs/fatsweep.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * a fat volume a machine stopped with mounted, made by hand through the
 * partition's block device: marked in use, with a cluster in use that no
 * name reaches, which is what a file unlinked while it was open leaves
 * when the machine stops before its last close. the next mount gives the
 * cluster back. a volume put away is mounted as it is, and either is put
 * away again when it comes down. this test is installed so only root may
 * run it, since only root may write a drive or mount one.
 */

#include "../kselftest.h"

#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>

#define SECTOR       512
#define TABLE_CLEAN  0x08000000u
#define BOOT_STATE   0x41
#define FAT_EOC      0x0fffffffu

static char s_arr_at[64];
static char s_arr_dev[16];

/* the volume, as its boot sector lays it out */
static uint32_t s_u_reserved, s_u_fats, s_u_table_sectors, s_u_clusters;

/* the first partition of the first drive that mounts as fat, at s_arr_at */
static bool mount_fat(void)
{
    for (int i_part = 1; i_part <= 15; i_part++) {
        snprintf(s_arr_dev, sizeof s_arr_dev, "/dev/sda%d", i_part);
        if (mount(s_arr_dev, s_arr_at, "vfat", 0, NULL) == 0) {
            return true;
        }
    }
    s_arr_dev[0] = '\0';
    return false;
}

static long long free_clusters(void)
{
    struct statfs st;
    return (statfs(s_arr_at, &st) == 0) ? (long long)st.f_bfree : -1;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
           | (uint32_t)p[3] << 24;
}

static bool layout(int i_fd)
{
    uint8_t arr_boot[SECTOR];
    if (pread(i_fd, arr_boot, SECTOR, 0) != SECTOR) {
        return false;
    }
    uint32_t u_per = arr_boot[13];
    s_u_reserved = (uint32_t)arr_boot[14] | (uint32_t)arr_boot[15] << 8;
    s_u_fats = arr_boot[16];
    s_u_table_sectors = get32(arr_boot + 36);
    uint32_t u_data = s_u_reserved + s_u_fats * s_u_table_sectors;
    uint32_t u_total = get32(arr_boot + 32);
    s_u_clusters = (u_per != 0 && u_total > u_data)
                   ? (u_total - u_data) / u_per : 0;
    return s_u_clusters > 2;
}

/* entry u_at of every copy of the table, or of the first when reading */
static bool entry(int i_fd, uint32_t u_at, uint32_t *p_value, bool b_set)
{
    for (uint32_t u_copy = 0; u_copy < (b_set ? s_u_fats : 1); u_copy++) {
        off_t i_where = ((off_t)s_u_reserved + (off_t)u_copy
                         * s_u_table_sectors) * SECTOR + (off_t)u_at * 4;
        uint8_t arr_got[4];
        if (!b_set) {
            if (pread(i_fd, arr_got, 4, i_where) != 4) {
                return false;
            }
            *p_value = get32(arr_got);
            continue;
        }
        for (int i_at = 0; i_at < 4; i_at++) {
            arr_got[i_at] = (uint8_t)(*p_value >> (i_at * 8));
        }
        if (pwrite(i_fd, arr_got, 4, i_where) != 4) {
            return false;
        }
    }
    return true;
}

static bool put_away(int i_fd)
{
    uint32_t u_mark;
    uint8_t u_state;
    return entry(i_fd, 1, &u_mark, false)
           && pread(i_fd, &u_state, 1, BOOT_STATE) == 1
           && (u_mark & TABLE_CLEAN) != 0 && (u_state & 1) == 0;
}

/*
 * the last cluster the table says is free, made one in use that no name
 * reaches, on a volume marked in use or not: the cluster, or 0
 */
static uint32_t leave_lost(int i_fd, bool b_in_use)
{
    uint32_t u_lost = s_u_clusters + 1;
    uint32_t u_value = 1;
    while (u_lost >= 2 && entry(i_fd, u_lost, &u_value, false)
           && (u_value & 0x0fffffff) != 0) {
        u_lost--;
    }
    uint32_t u_mark;
    u_value = FAT_EOC;
    if (u_lost < 2 || !entry(i_fd, u_lost, &u_value, true)
        || !entry(i_fd, 1, &u_mark, false)) {
        return 0;
    }
    u_mark = b_in_use ? (u_mark & ~TABLE_CLEAN) : (u_mark | TABLE_CLEAN);
    return (entry(i_fd, 1, &u_mark, true) && fsync(i_fd) == 0) ? u_lost : 0;
}

int main(void)
{
    ksft_print_header();
    ksft_set_plan(6);
    snprintf(s_arr_at, sizeof s_arr_at, "/tmp/fatsweep-%d", (int)getpid());

    bool b_mounted = mkdir(s_arr_at, 0755) == 0 && mount_fat();
    long long i_free = b_mounted ? free_clusters() : -1;
    bool b_down = b_mounted && umount2(s_arr_at, 0) == 0;
    int i_fd = b_down ? open(s_arr_dev, O_RDWR) : -1;
    ksft_test_result(i_fd >= 0 && i_free > 0 && layout(i_fd)
                     && put_away(i_fd),
                     "the disk's fat partition mounts, and comes down put "
                     "away\n");

    /* a machine that stopped with it mounted, and a cluster left */
    uint32_t u_lost = (i_fd >= 0) ? leave_lost(i_fd, true) : 0;
    bool b_again = u_lost != 0 && mount_fat();
    long long i_now = b_again ? free_clusters() : -1;
    if (i_now != i_free) {
        ksft_print_msg("%lld clusters free before, %lld after\n", i_free,
                       i_now);
    }
    uint32_t u_value = 1;
    ksft_test_result(b_again && i_now == i_free
                     && entry(i_fd, u_lost, &u_value, false)
                     && (u_value & 0x0fffffff) == 0,
                     "left in use, its next mount gives back a cluster no "
                     "name reaches\n");
    ksft_test_result(b_again && !put_away(i_fd),
                     "and says it is in use while it is mounted\n");
    ksft_test_result(b_again && umount2(s_arr_at, 0) == 0 && put_away(i_fd),
                     "and put away once it comes down\n");

    /* one put away is not swept: what is on it is as it was left */
    u_lost = (i_fd >= 0) ? leave_lost(i_fd, false) : 0;
    b_again = u_lost != 0 && mount_fat();
    i_now = b_again ? free_clusters() : -1;
    ksft_test_result(b_again && i_now == i_free - 1,
                     "a volume put away is mounted as it is\n");
    u_value = 0;
    ksft_test_result(b_again && umount2(s_arr_at, 0) == 0 && put_away(i_fd)
                     && entry(i_fd, u_lost, &u_value, true),
                     "and put away again, with the cluster given back by "
                     "hand\n");

    if (i_fd >= 0) {
        close(i_fd);
    }
    rmdir(s_arr_at);
    ksft_finished();
}
