// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/busybox/shell.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * busybox, built for linux and not touched, on this kernel: its shell
 * running its ls, sed and awk over files the script made, a pipeline of
 * them, and the script's exit status coming back as the shell's.
 */

#include "../kselftest.h"

#include <sys/stat.h>

#define OUT_MAX     4096
#define LINK_BYTES  64

/* where busybox installs itself, and nothing else on the way */
#define PATH_ENV    "PATH=/bin:/sbin:/usr/bin:/usr/sbin"

#define FILES_SCRIPT                                                    \
    "set -e\n"                                                          \
    "d=/tmp/busybox-shell.$$\n"                                         \
    "mkdir \"$d\"\n"                                                    \
    "cd \"$d\"\n"                                                       \
    "printf 'one 1\\ntwo 2\\nthree 3\\n' > list\n"                      \
    ": > b\n"                                                           \
    ": > a\n"                                                           \
    "ls\n"                                                              \
    "sed -n 's/^t\\(.*\\) \\([0-9]\\)$/\\2:\\1/p' list\n"               \
    "awk '{ s += $2 } END { print s }' list\n"                          \
    "cd /\n"                                                            \
    "rm -r \"$d\"\n"
#define FILES_WANT  "a\nb\nlist\n2:wo\n3:hree\n6\n"

#define PIPE_SCRIPT                                                     \
    "printf 'b\\na\\nc\\n' | sed 's/^/x/' | awk '{ print NR \":\" $0 }'"
#define PIPE_WANT   "1:xb\n2:xa\n3:xc\n"

static char s_arr_out[OUT_MAX];

/*
 * the script, run by /bin/sh with a PATH and nothing else in its
 * environment: what it printed, both streams, in s_arr_out, and its
 * wait status, or -1 when it could not be run
 */
static int run(const char *str_script)
{
    int arr_fds[2];
    int i_status = -1;
    size_t sz_got = 0;

    s_arr_out[0] = '\0';
    if (pipe(arr_fds) != 0) {
        return -1;
    }
    pid_t i_pid = fork();
    if (i_pid == 0) {
        char *arr_env[] = { PATH_ENV, NULL };
        dup2(arr_fds[1], 1);
        dup2(arr_fds[1], 2);
        close(arr_fds[0]);
        close(arr_fds[1]);
        execle("/bin/sh", "sh", "-c", str_script, (char *)NULL, arr_env);
        _exit(127);
    }
    close(arr_fds[1]);
    for (ssize_t i_n; sz_got < sizeof s_arr_out - 1
                      && (i_n = read(arr_fds[0], s_arr_out + sz_got,
                                     sizeof s_arr_out - 1 - sz_got)) > 0; ) {
        sz_got += (size_t)i_n;
    }
    s_arr_out[sz_got] = '\0';
    close(arr_fds[0]);
    if (i_pid < 0 || waitpid(i_pid, &i_status, 0) != i_pid) {
        return -1;
    }
    return i_status;
}

/* what was wanted and what came back, a line at a time */
static void show(const char *str_want)
{
    ksft_print_msg("wanted:\n");
    for (const char *p_at = str_want; *p_at != '\0'; ) {
        int i_len = (int)strcspn(p_at, "\n");
        ksft_print_msg("  %.*s\n", i_len, p_at);
        p_at += i_len + (p_at[i_len] == '\n');
    }
    ksft_print_msg("got:\n");
    for (const char *p_at = s_arr_out; *p_at != '\0'; ) {
        int i_len = (int)strcspn(p_at, "\n");
        ksft_print_msg("  %.*s\n", i_len, p_at);
        p_at += i_len + (p_at[i_len] == '\n');
    }
}

static bool says(int i_status, const char *str_want)
{
    bool b_same = ksft_exited(i_status, 0) && ksft_streq(s_arr_out, str_want);
    if (!b_same) {
        ksft_print_msg("the script ended with status 0x%x\n", i_status);
        show(str_want);
    }
    return b_same;
}

int main(void)
{
    char arr_link[LINK_BYTES];
    struct stat st;

    ksft_print_header();
    ksft_set_plan(4);

    ssize_t i_len = readlink("/bin/sh", arr_link, sizeof arr_link - 1);
    arr_link[i_len > 0 ? i_len : 0] = '\0';
    ksft_test_result(stat("/bin/busybox", &st) == 0
                     && (st.st_mode & S_IXOTH) != 0
                     && ksft_streq(arr_link, "busybox"),
                     "/bin/sh is a link to /bin/busybox, as busybox "
                     "installs itself\n");

    ksft_test_result(says(run(FILES_SCRIPT), FILES_WANT),
                     "its shell runs its ls, sed and awk over files the "
                     "script made, and says what they say\n");
    ksft_test_result(says(run(PIPE_SCRIPT), PIPE_WANT),
                     "a pipeline of sed into awk hands each line on, in "
                     "order\n");

    int i_status = run("exit 7");
    if (!ksft_exited(i_status, 7)) {
        ksft_print_msg("wanted an exit with 7, read 0x%x\n", i_status);
    }
    ksft_test_result(ksft_exited(i_status, 7),
                     "and the shell's exit status is the script's\n");
    ksft_finished();
}
