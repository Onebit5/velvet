// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/sched/itimer.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the real time interval timer: when it goes off, on what beat, and whose.
 */

#include "../kselftest.h"

#include <sys/time.h>

#define BEAT_MS 50
#define SLOW_MS 200

static volatile sig_atomic_t s_i_caught;

static void note(int i_sig)
{
    s_i_caught = i_sig;
}

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static long ms_of(const struct timeval *p_tv)
{
    return p_tv->tv_sec * 1000 + (p_tv->tv_usec + 999) / 1000;
}

/*
 * the timer set to go off in i_ms and every i_every after, and when it
 * was set: read before and after, and set again until the clock had not
 * moved between, so the time it is counted from is the time read
 */
static long set_at(long i_ms, long i_every)
{
    struct itimerval it = {
        .it_value = { i_ms / 1000, (i_ms % 1000) * 1000 },
        .it_interval = { i_every / 1000, (i_every % 1000) * 1000 },
    };
    for (;;) {
        long i_before = now_ms();
        setitimer(ITIMER_REAL, &it, NULL);
        if (now_ms() == i_before) {
            return i_before;
        }
    }
}

/* how long it has left, and in *p_at when that was asked, the same way */
static long left_at(long *p_at)
{
    struct itimerval it;
    for (;;) {
        long i_before = now_ms();
        getitimer(ITIMER_REAL, &it);
        if (now_ms() == i_before) {
            *p_at = i_before;
            return ms_of(&it.it_value);
        }
    }
}

int main(void)
{
    struct itimerval off = { 0 };
    sigset_t alrm;
    sigset_t waiting;
    int arr_fds[2];
    char c_byte;
    int i_status = -1;

    ksft_print_header();
    ksft_set_plan(5);

    sigemptyset(&alrm);
    sigaddset(&alrm, SIGALRM);

    /* a read nothing will ever end, ended by the alarm and no sooner */
    struct sigaction act = { .sa_handler = note };
    sigaction(SIGALRM, &act, NULL);
    pipe(arr_fds);
    s_i_caught = 0;
    long i_from = set_at(100, 0);
    bool b_cut = read(arr_fds[0], &c_byte, 1) == -1 && errno == EINTR;
    long i_took = now_ms() - i_from;
    ksft_test_result(b_cut && s_i_caught == SIGALRM && i_took >= 100
                     && i_took < 1000,
                     "an alarm ends a read nothing else would, when it is "
                     "due\n");
    close(arr_fds[0]);
    close(arr_fds[1]);

    /*
     * one that repeats is set again as its signal is taken, and not
     * before: blocked, so the signal waits, and the timer with it
     */
    sigprocmask(SIG_BLOCK, &alrm, NULL);
    i_from = set_at(SLOW_MS, SLOW_MS);
    ksft_sleep_ms(2 * SLOW_MS + SLOW_MS / 2);
    struct itimerval it;
    getitimer(ITIMER_REAL, &it);
    ksft_test_result(it.it_value.tv_sec == 0 && it.it_value.tv_usec == 0
                     && ms_of(&it.it_interval) == SLOW_MS,
                     "an interval timer whose signal waits to be taken is "
                     "not going off meanwhile\n");

    /*
     * and taken, it is on its beat: its times are counted from when it
     * was set, not from when it was taken, so what it has left is what is
     * left of the beat it is in. half a beat on, so the look that says so
     * comes well before the next
     */
    siginfo_t info;
    struct timespec limit = { 1, 0 };
    bool b_took = sigtimedwait(&alrm, &info, &limit) == SIGALRM;
    long i_at = 0;
    long i_left = left_at(&i_at);
    long i_want = SLOW_MS - (i_at - i_from) % SLOW_MS;
    long i_off = (i_left - i_want) % SLOW_MS;
    if (i_off < 0) {
        i_off += SLOW_MS;
    }
    if (i_off > SLOW_MS / 2) {
        i_off = SLOW_MS - i_off;
    }
    ksft_test_result(b_took && i_off <= 2,
                     "taken, it is set again on its beat: %ld ms left, %ld "
                     "on the beat\n", i_left, i_want);

    /* and goes on going off, as often as it says */
    set_at(BEAT_MS, BEAT_MS);
    int i_times = 0;
    while (sigpending(&waiting) == 0 && sigismember(&waiting, SIGALRM)) {
        sigtimedwait(&alrm, &info, &limit);
    }
    i_from = now_ms();
    for (int i_n = 0; i_n < 4; i_n++) {
        i_times += sigtimedwait(&alrm, &info, &limit) == SIGALRM;
    }
    i_took = now_ms() - i_from;
    ksft_test_result(i_times == 4 && i_took >= 3 * BEAT_MS,
                     "and goes off every time, a beat apart\n");
    setitimer(ITIMER_REAL, &off, NULL);
    sigprocmask(SIG_UNBLOCK, &alrm, NULL);

    /* a child starts with no timer, whatever its parent has set */
    set_at(10000, 0);
    pid_t i_pid = fork();
    if (i_pid == 0) {
        struct itimerval it;
        getitimer(ITIMER_REAL, &it);
        _exit(it.it_value.tv_sec == 0 && it.it_value.tv_usec == 0 ? 0 : 1);
    }
    waitpid(i_pid, &i_status, 0);
    struct itimerval mine;
    getitimer(ITIMER_REAL, &mine);
    ksft_test_result(ksft_exited(i_status, 0) && mine.it_value.tv_sec > 0,
                     "a child starts with no alarm, and its parent's is "
                     "still set\n");
    setitimer(ITIMER_REAL, &off, NULL);

    ksft_finished();
}
