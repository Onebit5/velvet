// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/fs/fdtable.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * descriptors as far as RLIMIT_NOFILE goes: thousands open, each the
 * lowest free, one far past them by dup2, what /proc shows of them,
 * select and poll past FD_SETSIZE, a fork's child holding them all and
 * exec closing the ones marked, a limit lowered under what is open.
 */

#include "../kselftest.h"

#include <dirent.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/select.h>

#define LIMIT    4096           /* the soft limit the test runs under */
#define OPEN     3000           /* descriptors 0 to OPEN - 1 held open */
#define FAR      4000           /* one past them, marked close-on-exec */
#define SELECTED 4090           /* a pipe's read end, past FD_SETSIZE */

#define TEXT_MAX 4096
static char s_arr_text[TEXT_MAX];
static struct pollfd s_arr_poll[LIMIT + 1];

static bool is_open(int i_fd)
{
    return fcntl(i_fd, F_GETFD) != -1;
}

static int count_open(void)
{
    int i_open = 0;
    for (int i_fd = 0; i_fd < LIMIT; i_fd++) {
        i_open += is_open(i_fd) ? 1 : 0;
    }
    return i_open;
}

/* the exec'd child: what it was handed, as bits of its exit code */
static int as_child(void)
{
    int i_bits = 0;

    i_bits |= (!is_open(FAR) && errno == EBADF) ? 1 : 0;
    i_bits |= (is_open(FAR + 1) && is_open(OPEN - 1)) ? 2 : 0;
    i_bits |= is_open(SELECTED) ? 4 : 0;
    return i_bits;
}

/* how many names /proc/self/fd has, . and .. aside: -1 for none */
static int listed(void)
{
    DIR *p_dir = opendir("/proc/self/fd");
    struct dirent *p_ent;
    int i_count = 0;

    if (p_dir == NULL) {
        return -1;
    }
    while ((p_ent = readdir(p_dir)) != NULL) {
        i_count += (p_ent->d_name[0] != '.') ? 1 : 0;
    }
    closedir(p_dir);
    return i_count;
}

/* the FDSize line of /proc/self/status, or -1 */
static long fd_size(void)
{
    int64_t i_len = ksft_read_file("/proc/self/status", s_arr_text,
                                   TEXT_MAX - 1);
    if (i_len <= 0) {
        return -1;
    }
    s_arr_text[i_len] = '\0';
    const char *str_at = strstr(s_arr_text, "\nFDSize:\t");
    return (str_at != NULL) ? strtol(str_at + 9, NULL, 10) : -1;
}

int main(int i_argc, char **pp_argv)
{
    struct rlimit limit;
    int arr_pipe[2];

    if (i_argc == 2 && ksft_streq(pp_argv[1], "child")) {
        return as_child();
    }
    ksft_print_header();
    ksft_set_plan(10);

    /* whatever the test was started with past stderr is not its own */
    for (int i_fd = 3; i_fd < LIMIT; i_fd++) {
        close(i_fd);
    }

    getrlimit(RLIMIT_NOFILE, &limit);
    limit.rlim_cur = LIMIT;
    ksft_test_result(limit.rlim_max >= LIMIT
                     && setrlimit(RLIMIT_NOFILE, &limit) == 0,
                     "the soft limit raised to %d\n", LIMIT);

    int i_base = open("/dev/null", O_RDONLY);
    bool b_lowest = i_base == 3;
    for (int i_want = 4; b_lowest && i_want < OPEN; i_want++) {
        b_lowest = dup(i_base) == i_want;
    }
    ksft_test_result(b_lowest, "%d descriptors open, each the lowest free\n",
                     OPEN);

    ksft_test_result(dup2(i_base, FAR) == FAR
                     && fcntl(i_base, F_DUPFD, 3500) == 3500
                     && fcntl(i_base, F_DUPFD, FAR) == FAR + 1
                     && fcntl(i_base, F_DUPFD, LIMIT) == -1
                     && errno == EINVAL,
                     "dup2 past them, and F_DUPFD from where it is asked\n");

    /* the directory being read is open too, and listed */
    ksft_test_result(listed() == count_open() + 1 && fd_size() > FAR + 1,
                     "/proc/self/fd lists every one, and FDSize has room\n");

    pipe(arr_pipe);
    dup2(arr_pipe[0], SELECTED);
    write(arr_pipe[1], "x", 1);
    static uint64_t s_arr_read[LIMIT / 64];
    static uint64_t s_arr_write[LIMIT / 64];
    s_arr_read[SELECTED / 64] = 1ull << (SELECTED % 64);
    s_arr_read[i_base / 64] |= 1ull << (i_base % 64);
    s_arr_write[0] = 0;
    struct timeval tv = { 0, 0 };
    int i_ready = select(SELECTED + 1, (fd_set *)s_arr_read,
                         (fd_set *)s_arr_write, NULL, &tv);
    ksft_test_result(i_ready == 2
                     && (s_arr_read[SELECTED / 64]
                         == 1ull << (SELECTED % 64))
                     && (s_arr_read[i_base / 64] & (1ull << (i_base % 64))),
                     "select hears a descriptor past FD_SETSIZE\n");

    for (int i_at = 0; i_at <= LIMIT; i_at++) {
        s_arr_poll[i_at] = (struct pollfd){ .fd = -1 };
    }
    s_arr_poll[LIMIT - 1] = (struct pollfd){ .fd = SELECTED,
                                             .events = POLLIN };
    ksft_test_result(poll(s_arr_poll, LIMIT, 0) == 1
                     && s_arr_poll[LIMIT - 1].revents == POLLIN
                     && poll(s_arr_poll, LIMIT + 1, 0) == -1
                     && errno == EINVAL,
                     "poll takes as many as the limit, and no more\n");

    int i_status = 0;
    fcntl(FAR, F_SETFD, FD_CLOEXEC);
    pid_t i_pid = fork();
    if (i_pid == 0) {
        char *arr_argv[] = { pp_argv[0], "child", NULL };
        execv(pp_argv[0], arr_argv);
        _exit(255);
    }
    waitpid(i_pid, &i_status, 0);
    ksft_test_result(WIFEXITED(i_status) && WEXITSTATUS(i_status) == 7,
                     "a child holds them all, and exec closes the marked\n");

    limit.rlim_cur = 100;
    char arr_got[2] = { 0, 0 };
    bool b_lowered = setrlimit(RLIMIT_NOFILE, &limit) == 0;
    b_lowered = b_lowered && dup(i_base) == -1 && errno == EMFILE;
    b_lowered = b_lowered && dup2(i_base, 200) == -1 && errno == EBADF;
    write(arr_pipe[1], "y", 1);
    b_lowered = b_lowered && read(SELECTED, arr_got, 2) == 2
                && arr_got[0] == 'x' && arr_got[1] == 'y';
    ksft_test_result(b_lowered,
                     "a limit lowered under them opens no more, and keeps "
                     "what is open\n");

    limit.rlim_cur = LIMIT;
    setrlimit(RLIMIT_NOFILE, &limit);
    close(1000);
    ksft_test_result(dup(i_base) == 1000,
                     "one closed is the lowest free again\n");

    for (int i_fd = 3; i_fd < LIMIT; i_fd++) {
        close(i_fd);
    }
    ksft_test_result(open("/dev/null", O_RDONLY) == 3
                     && listed() == count_open() + 1 && count_open() <= 4,
                     "and all closed, the table is as it started\n");
    ksft_finished();
}
