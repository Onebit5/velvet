// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/fs/fatorphan.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * a file on fat unlinked while it is open: still there for the
 * descriptor to read and write, not the file next named where its name
 * was, and its space back once the last descriptor closes. and one
 * renamed while it is open, which its descriptor writes under its new
 * name. fat keeps no inodes, so the file an open is has to be kept
 * apart from the place its name was. this test is installed so only
 * root may run it, since only root may mount the disk's fat partition.
 */

#include "../kselftest.h"

#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>

#define CHUNK 4096

static char s_arr_at[64];
static char s_arr_old[96];
static char s_arr_new[96];
static char s_arr_moved[96];

/* the first partition of the first drive that mounts as fat, at s_arr_at */
static bool mount_fat(void)
{
    char arr_dev[16];
    for (int i_part = 1; i_part <= 15; i_part++) {
        snprintf(arr_dev, sizeof arr_dev, "/dev/sda%d", i_part);
        if (mount(arr_dev, s_arr_at, "vfat", 0, NULL) == 0) {
            return true;
        }
    }
    return false;
}

static long long free_blocks(void)
{
    struct statfs st;
    return (statfs(s_arr_at, &st) == 0) ? (long long)st.f_bfree : -1;
}

static bool reads(int i_fd, off_t i_at, const char *str_want, size_t sz_len)
{
    char arr_got[CHUNK];
    return sz_len <= sizeof arr_got
           && pread(i_fd, arr_got, sz_len, i_at) == (ssize_t)sz_len
           && memcmp(arr_got, str_want, sz_len) == 0;
}

int main(void)
{
    static char s_arr_fill[CHUNK];
    struct stat st;

    ksft_print_header();
    ksft_set_plan(6);
    snprintf(s_arr_at, sizeof s_arr_at, "/tmp/fatorphan-%d", (int)getpid());
    snprintf(s_arr_old, sizeof s_arr_old, "%s/old.bin", s_arr_at);
    snprintf(s_arr_new, sizeof s_arr_new, "%s/new.bin", s_arr_at);
    snprintf(s_arr_moved, sizeof s_arr_moved, "%s/moved.bin", s_arr_at);

    bool b_mounted = mkdir(s_arr_at, 0755) == 0 && mount_fat();
    ksft_test_result(b_mounted, "the disk's fat partition mounts at %s\n",
                     s_arr_at);

    long long i_before = free_blocks();
    memset(s_arr_fill, 'o', sizeof s_arr_fill);
    int i_old = b_mounted ? open(s_arr_old, O_RDWR | O_CREAT | O_TRUNC, 0600)
                          : -1;
    bool b_made = i_old >= 0
                  && write(i_old, s_arr_fill, CHUNK) == CHUNK
                  && unlink(s_arr_old) == 0;
    ksft_test_result(b_made && access(s_arr_old, F_OK) != 0
                     && reads(i_old, 0, s_arr_fill, CHUNK),
                     "a file on fat unlinked while it is open has no name, "
                     "and its descriptor still reads what was in it\n");

    memset(s_arr_fill, 'p', sizeof s_arr_fill);
    ksft_test_result(i_old >= 0
                     && pwrite(i_old, s_arr_fill, CHUNK, CHUNK) == CHUNK
                     && reads(i_old, CHUNK, s_arr_fill, CHUNK),
                     "and writes to it past its old end, and reads that "
                     "back\n");

    /*
     * the next file is named where the old name was, and a write through
     * the old descriptor, which grows nothing and changes the start of
     * the file, has no record of a name to correct, least of all the new
     * one's
     */
    int i_new = b_mounted ? open(s_arr_new, O_RDWR | O_CREAT | O_TRUNC, 0600)
                          : -1;
    bool b_new = i_new >= 0 && write(i_new, "new", 3) == 3;
    bool b_old = i_old >= 0 && pwrite(i_old, "OLD", 3, 0) == 3;
    ksft_test_result(b_new && b_old && reads(i_new, 0, "new", 3)
                     && stat(s_arr_new, &st) == 0 && st.st_size == 3
                     && reads(i_old, 0, "OLD", 3),
                     "a file named after it is not what its descriptor "
                     "writes to\n");

    /*
     * and that one renamed while it is open, its name's record moved
     * somewhere else, and written through the descriptor it had before
     */
    bool b_moved = i_new >= 0 && rename(s_arr_new, s_arr_moved) == 0;
    ksft_test_result(b_moved && pwrite(i_new, "more", 4, 3) == 4
                     && stat(s_arr_moved, &st) == 0 && st.st_size == 7,
                     "a file renamed while it is open grows under its new "
                     "name\n");
    if (i_new >= 0) {
        close(i_new);
    }
    unlink(s_arr_moved);
    if (i_old >= 0) {
        close(i_old);
    }
    long long i_after = free_blocks();
    if (i_after != i_before) {
        ksft_print_msg("%lld blocks free before, %lld after\n", i_before,
                       i_after);
    }
    ksft_test_result(i_before >= 0 && i_after == i_before,
                     "and once its last descriptor closes, every block it "
                     "had is free again\n");

    if (b_mounted) {
        umount2(s_arr_at, 0);
    }
    rmdir(s_arr_at);
    ksft_finished();
}
