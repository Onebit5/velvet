// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/fs/orphan.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * a file on the disk unlinked while it is open: still there for the
 * descriptor to read and write, not the file the next one made is
 * given, and its space back once the last descriptor closes.
 */

#include "../kselftest.h"

#include <sys/stat.h>
#include <sys/statfs.h>

#define CHUNK 4096

static char s_arr_old[64];
static char s_arr_new[64];

/* the free blocks of the filesystem under /tmp, or -1 */
static long long free_blocks(void)
{
    struct statfs st;
    return (statfs("/tmp", &st) == 0) ? (long long)st.f_bfree : -1;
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

    ksft_print_header();
    ksft_set_plan(4);
    snprintf(s_arr_old, sizeof s_arr_old, "/tmp/orphan-old-%d", (int)getpid());
    snprintf(s_arr_new, sizeof s_arr_new, "/tmp/orphan-new-%d", (int)getpid());

    long long i_before = free_blocks();
    memset(s_arr_fill, 'o', sizeof s_arr_fill);
    int i_old = open(s_arr_old, O_RDWR | O_CREAT | O_TRUNC, 0600);
    bool b_made = i_old >= 0
                  && write(i_old, s_arr_fill, CHUNK) == CHUNK
                  && unlink(s_arr_old) == 0;
    ksft_test_result(b_made && access(s_arr_old, F_OK) != 0
                     && reads(i_old, 0, s_arr_fill, CHUNK),
                     "a file unlinked while it is open has no name, and its "
                     "descriptor still reads what was in it\n");

    /* past its old end, where a write has to find blocks for it */
    memset(s_arr_fill, 'p', sizeof s_arr_fill);
    ksft_test_result(i_old >= 0
                     && pwrite(i_old, s_arr_fill, CHUNK, CHUNK) == CHUNK
                     && reads(i_old, CHUNK, s_arr_fill, CHUNK),
                     "and writes to it, and reads that back\n");

    /*
     * the next file made may be given an inode the unlink gave back. a
     * file still open has given nothing back, so what its descriptor
     * writes is in it, and not in the new one
     */
    int i_new = open(s_arr_new, O_RDWR | O_CREAT | O_TRUNC, 0600);
    bool b_new = i_new >= 0 && write(i_new, "new", 3) == 3;
    bool b_old = i_old >= 0 && pwrite(i_old, "OLD", 3, 0) == 3;
    ksft_test_result(b_new && b_old && reads(i_new, 0, "new", 3)
                     && reads(i_old, 0, "OLD", 3),
                     "a file made after it is not what its descriptor "
                     "writes to\n");

    if (i_new >= 0) {
        close(i_new);
    }
    unlink(s_arr_new);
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
    ksft_finished();
}
