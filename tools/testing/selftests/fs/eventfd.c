// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/fs/eventfd.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * eventfd: a counter added to by writes and taken by reads, all at once
 * or one at a time, waited on while there is nothing to take or no room
 * to add, polled, woken by another process, cut short by a signal, and
 * what /proc and fstat say of it.
 */

#include "../kselftest.h"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <sys/time.h>

#define TRIPS    100
#define TRIPS_MS 1000
#define GIVE_UP  5000

static char s_arr_proc[64];

static void caught(int i_sig)
{
    (void)i_sig;
}

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool reads(int i_fd, uint64_t u_want)
{
    uint64_t u_got = 0;
    return read(i_fd, &u_got, sizeof u_got) == sizeof u_got
           && u_got == u_want;
}

static bool writes(int i_fd, uint64_t u_add)
{
    return write(i_fd, &u_add, sizeof u_add) == sizeof u_add;
}

static short revents(int i_fd)
{
    struct pollfd one = { .fd = i_fd, .events = POLLIN | POLLOUT };
    return (poll(&one, 1, 0) == 1) ? one.revents : 0;
}

int main(void)
{
    uint64_t u_value = 0;
    char arr_link[64] = "";
    struct stat st;

    ksft_print_header();
    ksft_set_plan(10);

    int i_fd = eventfd(3, EFD_NONBLOCK);
    bool b_ok = reads(i_fd, 3);
    b_ok = b_ok && read(i_fd, &u_value, sizeof u_value) == -1
           && errno == EAGAIN;
    ksft_test_result(b_ok, "a read takes the count it started with, and "
                     "then there is none\n");

    ksft_test_result(writes(i_fd, 1) && writes(i_fd, 2) && reads(i_fd, 3),
                     "writes add up, and a read takes them all\n");

    int i_sem = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK | EFD_CLOEXEC);
    ksft_test_result(reads(i_sem, 1) && reads(i_sem, 1)
                     && read(i_sem, &u_value, sizeof u_value) == -1
                     && errno == EAGAIN
                     && (fcntl(i_sem, F_GETFD) & FD_CLOEXEC)
                     && (fcntl(i_sem, F_GETFL) & O_ACCMODE) == O_RDWR,
                     "as a semaphore a read takes one at a time\n");

    u_value = UINT64_MAX;
    ksft_test_result(read(i_fd, arr_link, 4) == -1 && errno == EINVAL
                     && write(i_fd, &u_value, sizeof u_value) == -1
                     && errno == EINVAL,
                     "a read of less than 8 and adding all ones are EINVAL\n");

    ksft_test_result(revents(i_fd) == POLLOUT && writes(i_fd, UINT64_MAX - 1)
                     && revents(i_fd) == POLLIN
                     && !writes(i_fd, 1) && errno == EAGAIN
                     && reads(i_fd, UINT64_MAX - 1),
                     "polled, it is ready to read above 0 and to write "
                     "while there is room\n");

    /* blocking now: a child answers each of the parent's writes */
    int i_ping = eventfd(0, 0);
    int i_pong = eventfd(0, 0);
    pid_t i_pid = fork();
    if (i_pid == 0) {
        alarm(GIVE_UP / 1000);
        for (int i_trip = 0; i_trip < TRIPS; i_trip++) {
            if (!reads(i_ping, 1) || !writes(i_pong, 1)) {
                _exit(1);
            }
        }
        _exit(0);
    }
    long l_start = now_ms();
    b_ok = true;
    for (int i_trip = 0; b_ok && i_trip < TRIPS; i_trip++) {
        b_ok = writes(i_ping, 1) && reads(i_pong, 1);
    }
    long l_took = now_ms() - l_start;
    int i_status = 0;
    waitpid(i_pid, &i_status, 0);
    ksft_test_result(b_ok && WIFEXITED(i_status) && WEXITSTATUS(i_status) == 0
                     && l_took < TRIPS_MS,
                     "%d round trips with another process in %ld ms\n",
                     TRIPS, l_took);

    struct sigaction act = { .sa_handler = caught };
    sigaction(SIGALRM, &act, NULL);
    struct itimerval tick = { .it_value = { 0, 100000 } };
    setitimer(ITIMER_REAL, &tick, NULL);
    ksft_test_result(read(i_ping, &u_value, sizeof u_value) == -1
                     && errno == EINTR,
                     "a signal ends a read waiting for a write\n");

    i_pid = fork();
    if (i_pid == 0) {
        usleep(50000);
        writes(i_ping, 7);
        _exit(0);
    }
    struct pollfd one = { .fd = i_ping, .events = POLLIN };
    l_start = now_ms();
    int i_ready = poll(&one, 1, GIVE_UP);
    l_took = now_ms() - l_start;
    waitpid(i_pid, NULL, 0);
    ksft_test_result(i_ready == 1 && one.revents == POLLIN && l_took < 1000
                     && reads(i_ping, 7),
                     "a poll is woken by another process's write\n");

    snprintf(s_arr_proc, sizeof s_arr_proc, "/proc/self/fd/%d", i_fd);
    ssize_t i_len = readlink(s_arr_proc, arr_link, sizeof arr_link - 1);
    arr_link[(i_len > 0) ? i_len : 0] = '\0';
    ksft_test_result(ksft_streq(arr_link, "anon_inode:[eventfd]"),
                     "its link in /proc names it: %s\n", arr_link);

    ksft_test_result(fstat(i_fd, &st) == 0 && (st.st_mode & S_IFMT) == 0
                     && (st.st_mode & 0777) == 0600,
                     "and fstat says it is a node with no type\n");
    ksft_finished();
}
