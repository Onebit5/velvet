// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/fs/rename.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * a rename onto a name that is taken, which is how a program puts a new
 * file where an old one was in one step: the name is the new file's at
 * once, a descriptor on the old one reads it still, a directory takes an
 * empty one's name and no other's, and the answers when it cannot are
 * the ones that say why. a directory moved into another names it in its
 * .., and never into itself, and a name moved off its filesystem is
 * EXDEV, which a program takes as its cue to copy.
 */

#include "../kselftest.h"

#include <dirent.h>
#include <sys/stat.h>

static char s_arr_at[64];

static bool reads(const char *str_path, const char *str_want)
{
    char arr_got[32];
    int i_fd = open(str_path, O_RDONLY);
    ssize_t i_got = (i_fd >= 0) ? read(i_fd, arr_got, sizeof arr_got) : -1;
    if (i_fd >= 0) {
        close(i_fd);
    }
    return i_got == (ssize_t)strlen(str_want)
           && memcmp(arr_got, str_want, (size_t)i_got) == 0;
}

static bool put(const char *str_path, const char *str_what)
{
    int i_fd = open(str_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    bool b_put = i_fd >= 0
                 && write(i_fd, str_what, strlen(str_what))
                    == (ssize_t)strlen(str_what);
    if (i_fd >= 0) {
        close(i_fd);
    }
    return b_put;
}

static const char *in(const char *str_name)
{
    static char s_arr_paths[4][96];
    static int s_i_next;
    char *str_path = s_arr_paths[s_i_next++ % 4];
    snprintf(str_path, sizeof s_arr_paths[0], "%s/%s", s_arr_at, str_name);
    return str_path;
}

/* the inode the .. of a directory names, as reading the directory says */
static ino_t up_of(const char *str_dir)
{
    ino_t i_up = 0;
    DIR *p_dir = opendir(str_dir);
    for (struct dirent *p_at; p_dir != NULL && (p_at = readdir(p_dir)); ) {
        if (strcmp(p_at->d_name, "..") == 0) {
            i_up = p_at->d_ino;
        }
    }
    if (p_dir != NULL) {
        closedir(p_dir);
    }
    return i_up;
}

static bool refused(const char *str_from, const char *str_to, int i_why)
{
    errno = 0;
    return rename(str_from, str_to) == -1 && errno == i_why;
}

int main(void)
{
    struct stat st_parent;

    ksft_print_header();
    ksft_set_plan(8);
    snprintf(s_arr_at, sizeof s_arr_at, "/tmp/rename-%d", (int)getpid());
    bool b_made = mkdir(s_arr_at, 0700) == 0;

    /* the old file open, and a new one renamed over its name */
    bool b_files = b_made && put(in("old"), "old") && put(in("new"), "new");
    int i_old = b_files ? open(in("old"), O_RDONLY) : -1;
    ksft_test_result(i_old >= 0 && rename(in("new"), in("old")) == 0
                     && reads(in("old"), "new")
                     && access(in("new"), F_OK) != 0,
                     "a file renamed onto a name that is taken has it\n");
    char arr_got[8];
    ksft_test_result(i_old >= 0 && pread(i_old, arr_got, 3, 0) == 3
                     && memcmp(arr_got, "old", 3) == 0,
                     "and a descriptor on the file that had it reads that "
                     "one still\n");
    if (i_old >= 0) {
        close(i_old);
    }

    ksft_test_result(rename(in("old"), in("old")) == 0
                     && reads(in("old"), "new"),
                     "a name renamed onto itself is left as it is\n");

    bool b_dirs = b_made && mkdir(in("empty"), 0700) == 0
                  && mkdir(in("full"), 0700) == 0
                  && put(in("full/in"), "in")
                  && mkdir(in("mover"), 0700) == 0
                  && put(in("mover/inside"), "inside");
    ksft_test_result(b_dirs && refused(in("mover"), in("full"), ENOTEMPTY)
                     && refused(in("old"), in("empty"), EISDIR)
                     && refused(in("mover"), in("old"), ENOTDIR),
                     "not a directory onto one with names in it, nor a file "
                     "onto a directory, nor a directory onto a file, and "
                     "each says which\n");
    ksft_test_result(b_dirs && rename(in("mover"), in("empty")) == 0
                     && reads(in("empty/inside"), "inside")
                     && access(in("mover"), F_OK) != 0,
                     "a directory renamed onto an empty one has its name\n");

    ksft_test_result(b_dirs && rename(in("empty"), in("full/moved")) == 0
                     && stat(in("full"), &st_parent) == 0
                     && up_of(in("full/moved")) == st_parent.st_ino,
                     "and one moved into another directory names it in "
                     "its ..\n");

    ksft_test_result(b_dirs && mkdir(in("full/moved/deeper"), 0700) == 0
                     && refused(in("full/moved"), in("full/moved/deeper/x"),
                                EINVAL)
                     && refused(in("full"), in("full/moved/x"), EINVAL)
                     && reads(in("full/moved/inside"), "inside"),
                     "a directory is not moved into itself, or under "
                     "itself: EINVAL\n");
    ksft_test_result(b_files && refused(in("old"), "/proc/velvet-rename",
                                        EXDEV),
                     "a name moved off its filesystem is EXDEV\n");

    rmdir(in("full/moved/deeper"));
    unlink(in("full/moved/inside"));
    rmdir(in("full/moved"));
    unlink(in("full/in"));
    rmdir(in("full"));
    unlink(in("old"));
    rmdir(s_arr_at);
    ksft_finished();
}
