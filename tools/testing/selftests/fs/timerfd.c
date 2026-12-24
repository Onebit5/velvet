// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/fs/timerfd.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * timerfd: a timer read as how many times it went off, once or on a
 * beat, from now or at a reading of its clock, what gettime and settime
 * say of it, a poll woken by it, and what may not be made or set.
 */

#include "../kselftest.h"

#include <poll.h>
#include <sys/timerfd.h>

#define EVERY_MS 20
#define GIVE_UP  5000

static char s_arr_proc[64];

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static struct timespec ts_ms(long l_ms)
{
    return (struct timespec){ l_ms / 1000, (l_ms % 1000) * 1000000 };
}

static long ms_of(struct timespec ts)
{
    return ts.tv_sec * 1000 + (ts.tv_nsec + 999999) / 1000000;
}

/* set to go off in l_value ms, then every l_every: what settime says */
static int set(int i_fd, long l_value, long l_every)
{
    struct itimerspec its = { .it_interval = ts_ms(l_every),
                              .it_value = ts_ms(l_value) };
    return timerfd_settime(i_fd, 0, &its, NULL);
}

/* the count a read gives, -1 for none */
static int64_t expirations(int i_fd)
{
    uint64_t u_count = 0;
    return (read(i_fd, &u_count, sizeof u_count) == sizeof u_count)
           ? (int64_t)u_count : -1;
}

int main(void)
{
    struct itimerspec its;
    char arr_link[64] = "";

    ksft_print_header();
    ksft_set_plan(11);

    int i_fd = timerfd_create(CLOCK_MONOTONIC, 0);
    ksft_test_result(i_fd >= 0 && timerfd_create(CLOCK_PROCESS_CPUTIME_ID, 0)
                     == -1 && errno == EINVAL
                     && timerfd_create(CLOCK_MONOTONIC, 0x1000) == -1
                     && errno == EINVAL,
                     "made on a clock it may be, and not on another\n");

    ksft_test_result(getuid() == 0
                     || (timerfd_create(CLOCK_REALTIME_ALARM, 0) == -1
                         && errno == EPERM),
                     "and the alarm clocks are root's\n");

    long l_start = now_ms();
    set(i_fd, 50, 0);
    int64_t i_count = expirations(i_fd);
    long l_took = now_ms() - l_start;
    ksft_test_result(i_count == 1 && l_took >= 45 && l_took < 1000,
                     "a read waits for it to go off once, %ld ms\n", l_took);

    ksft_test_result(timerfd_gettime(i_fd, &its) == 0
                     && its.it_value.tv_sec == 0 && its.it_value.tv_nsec == 0,
                     "and gone off once, it is set to nothing\n");

    int i_quiet = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    set(i_quiet, 10000, 0);
    ksft_test_result(expirations(i_quiet) == -1 && errno == EAGAIN
                     && (fcntl(i_quiet, F_GETFD) & FD_CLOEXEC),
                     "one that has not gone off is EAGAIN, not blocking\n");

    set(i_fd, EVERY_MS, EVERY_MS);
    l_start = now_ms();
    usleep(110000);
    i_count = expirations(i_fd);
    long l_beats = (now_ms() - l_start) / EVERY_MS;
    ksft_test_result(i_count >= 3 && i_count >= l_beats - 2
                     && i_count <= l_beats + 1,
                     "on a beat, a read counts every time it went off: "
                     "%lld for about %ld\n", (long long)i_count, l_beats);

    struct itimerspec was;
    ksft_test_result(timerfd_gettime(i_fd, &its) == 0
                     && ms_of(its.it_interval) == EVERY_MS
                     && ms_of(its.it_value) > 0
                     && ms_of(its.it_value) <= EVERY_MS
                     && timerfd_settime(i_fd, 0,
                                        &(struct itimerspec){ 0 }, &was) == 0
                     && ms_of(was.it_interval) == EVERY_MS,
                     "gettime says how long until it goes off and how "
                     "often, and settime what it was\n");

    ksft_test_result(timerfd_gettime(i_fd, &its) == 0
                     && ms_of(its.it_value) == 0 && ms_of(its.it_interval) == 0
                     && set(i_quiet, 0, 0) == 0
                     && expirations(i_quiet) == -1 && errno == EAGAIN,
                     "set to nothing, it never goes off\n");

    struct timespec ts_now;
    clock_gettime(CLOCK_MONOTONIC, &ts_now);
    its = (struct itimerspec){ .it_value = { ts_now.tv_sec - 1,
                                             ts_now.tv_nsec } };
    l_start = now_ms();
    bool b_past = timerfd_settime(i_fd, TFD_TIMER_ABSTIME, &its, NULL) == 0
                  && expirations(i_fd) == 1;
    ksft_test_result(b_past && now_ms() - l_start < 100,
                     "a time of its clock already past goes off at once\n");

    set(i_fd, 30, 0);
    struct pollfd one = { .fd = i_fd, .events = POLLIN };
    l_start = now_ms();
    int i_ready = poll(&one, 1, GIVE_UP);
    l_took = now_ms() - l_start;
    ksft_test_result(i_ready == 1 && one.revents == POLLIN && l_took >= 25
                     && l_took < 1000 && expirations(i_fd) == 1,
                     "a poll is woken as it goes off, %ld ms\n", l_took);

    snprintf(s_arr_proc, sizeof s_arr_proc, "/proc/self/fd/%d", i_fd);
    ssize_t i_len = readlink(s_arr_proc, arr_link, sizeof arr_link - 1);
    arr_link[(i_len > 0) ? i_len : 0] = '\0';
    ksft_test_result(ksft_streq(arr_link, "anon_inode:[timerfd]")
                     && read(i_fd, arr_link, 4) == -1 && errno == EINVAL
                     && write(i_fd, arr_link, 8) == -1 && errno == EINVAL,
                     "its link in /proc names it, a read of less than 8 "
                     "and a write are EINVAL\n");
    ksft_finished();
}
