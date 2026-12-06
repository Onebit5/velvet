// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/fs/opens.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * three opens of one file, made before any of them wrote to it: what
 * one writes the others read, at the length it made the file, an append
 * through one lands at the end the others made, and a truncate through
 * one is the length the others see. on ext4, under /tmp, and on fat,
 * where all a file has besides its record is where its chain starts,
 * which a write through one open gives a file another opened empty.
 * this test is installed so only root may run it, since only root may
 * mount the disk's fat partition.
 */

#include "../kselftest.h"

#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>

#define CHUNK 5000

static char s_arr_fat[64];

/* the first partition of the first drive that mounts as fat, at s_arr_fat */
static bool mount_fat(void)
{
    char arr_dev[16];
    for (int i_part = 1; i_part <= 15; i_part++) {
        snprintf(arr_dev, sizeof arr_dev, "/dev/sda%d", i_part);
        if (mount(arr_dev, s_arr_fat, "vfat", 0, NULL) == 0) {
            return true;
        }
    }
    return false;
}

static long long free_blocks(const char *str_dir)
{
    struct statfs st;
    return (statfs(str_dir, &st) == 0) ? (long long)st.f_bfree : -1;
}

static off_t size_of(int i_fd)
{
    struct stat st;
    return (fstat(i_fd, &st) == 0) ? st.st_size : -1;
}

static off_t size_at(const char *str_path)
{
    struct stat st;
    return (stat(str_path, &st) == 0) ? st.st_size : -1;
}

static bool reads(int i_fd, off_t i_at, const char *str_want, size_t sz_len)
{
    static char s_arr_got[CHUNK];
    return sz_len <= sizeof s_arr_got
           && pread(i_fd, s_arr_got, sizeof s_arr_got, i_at)
              == (ssize_t)sz_len
           && memcmp(s_arr_got, str_want, sz_len) == 0;
}

/* the five checks, on the filesystem str_dir is on, called str_fs */
static void opens(const char *str_dir, const char *str_fs, bool b_there)
{
    static char s_arr_fill[CHUNK];
    char arr_path[96];

    snprintf(arr_path, sizeof arr_path, "%s/opens-%d", str_dir,
             (int)getpid());
    long long i_before = b_there ? free_blocks(str_dir) : -1;
    int i_a = b_there ? open(arr_path, O_RDWR | O_CREAT | O_TRUNC, 0600)
                      : -1;
    int i_b = (i_a >= 0) ? open(arr_path, O_RDWR) : -1;
    int i_c = (i_a >= 0) ? open(arr_path, O_WRONLY | O_APPEND) : -1;
    bool b_open = i_a >= 0 && i_b >= 0 && i_c >= 0;

    memset(s_arr_fill, 'a', sizeof s_arr_fill);
    bool b_grew = b_open && write(i_a, s_arr_fill, CHUNK) == CHUNK;
    ksft_test_result(b_grew && size_of(i_b) == CHUNK
                     && lseek(i_b, 0, SEEK_END) == CHUNK
                     && reads(i_b, 0, s_arr_fill, CHUNK),
                     "%s: a write through one open is the length and the "
                     "bytes another opened before it reads\n", str_fs);

    /*
     * the second open looked at the file when it was empty. its write is
     * into the file the first one grew, not a file of its own the record
     * is then made to name
     */
    memcpy(s_arr_fill, "BBBB", 4);
    ksft_test_result(b_open && pwrite(i_b, "BBBB", 4, 0) == 4
                     && reads(i_a, 0, s_arr_fill, CHUNK)
                     && size_at(arr_path) == CHUNK,
                     "%s: and a write through the other is into the same "
                     "file, which stays as long\n", str_fs);

    ksft_test_result(b_open && write(i_c, "end", 3) == 3
                     && size_of(i_a) == CHUNK + 3
                     && reads(i_b, CHUNK, "end", 3),
                     "%s: an append through a third lands at the end the "
                     "first made\n", str_fs);

    /*
     * cut to nothing through one, which on fat gives its chain back, and
     * written through another, which has to start the file again rather
     * than write into clusters that are free
     */
    bool b_cut = b_open && ftruncate(i_a, 10) == 0 && size_of(i_b) == 10
                 && reads(i_b, 0, "BBBBaaaaaa", 10)
                 && ftruncate(i_a, 0) == 0 && size_of(i_c) == 0;
    ksft_test_result(b_cut && pwrite(i_b, "after", 5, 0) == 5
                     && reads(i_a, 0, "after", 5)
                     && size_at(arr_path) == 5,
                     "%s: a truncate through one is the length the others "
                     "see, and where their next write starts it again\n",
                     str_fs);

    int arr_fds[] = { i_a, i_b, i_c };
    for (size_t sz_at = 0; sz_at < sizeof arr_fds / sizeof arr_fds[0];
         sz_at++) {
        if (arr_fds[sz_at] >= 0) {
            close(arr_fds[sz_at]);
        }
    }
    unlink(arr_path);
    long long i_after = b_there ? free_blocks(str_dir) : -1;
    if (i_after != i_before) {
        ksft_print_msg("%s: %lld blocks free before, %lld after\n", str_fs,
                       i_before, i_after);
    }
    ksft_test_result(i_before >= 0 && i_after == i_before,
                     "%s: and once the last of them closes, every block it "
                     "had is free again\n", str_fs);
}

int main(void)
{
    ksft_print_header();
    ksft_set_plan(11);
    opens("/tmp", "ext4", true);

    snprintf(s_arr_fat, sizeof s_arr_fat, "/tmp/opens-fat-%d", (int)getpid());
    bool b_mounted = mkdir(s_arr_fat, 0755) == 0 && mount_fat();
    ksft_test_result(b_mounted, "the disk's fat partition mounts at %s\n",
                     s_arr_fat);
    opens(s_arr_fat, "fat", b_mounted);
    if (b_mounted) {
        umount2(s_arr_fat, 0);
    }
    rmdir(s_arr_fat);
    ksft_finished();
}
