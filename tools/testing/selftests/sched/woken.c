// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/sched/woken.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * waits for a child and for a signal woken by what they wait for: a
 * child's stop, its exit, a vfork's child letting its parent go, a
 * signal to sigsuspend, sigtimedwait and nanosleep, and a thread woken
 * while a core sits idle. a hundred round trips take a moment when every
 * wait is woken, and at least a second when each sleeps out a 10 ms
 * slice before looking again; fifty to a thread an idle core takes, a
 * moment, and twice the time allowed when the core looks for work only
 * as its quantum runs out.
 */

#define _GNU_SOURCE
#include "../kselftest.h"

#include <sched.h>

#define TRIPS      100
#define TRIPS_MS   1000         /* a 10 ms slice a trip would take */
#define IDLE_TRIPS 50
#define IDLE_MS    100          /* half what a look at the quantum's end took */
#define GIVE_UP    5000         /* a wait nothing wakes fails, not hangs */

static volatile sig_atomic_t s_i_caught;

static void caught(int i_sig)
{
    s_i_caught = i_sig;
}

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool quick(const char *str_what, long i_took, long i_bound)
{
    if (i_took < 0 || i_took >= i_bound) {
        ksft_print_msg("%s took %ld ms\n", str_what, i_took);
    }
    return i_took >= 0 && i_took < i_bound;
}

/* a child's end, collected: whether it exited with 0 */
static bool collected(pid_t i_pid, bool b_ok)
{
    int i_status = 0;

    if (i_pid <= 0) {
        return false;
    }
    if (!b_ok) {
        kill(i_pid, SIGKILL);
    }
    return waitpid(i_pid, &i_status, 0) == i_pid && b_ok
           && ksft_exited(i_status, 0);
}

/*
 * TRIPS stops of a child, each waited for with WUNTRACED and continued:
 * how long they took in ms, or -1 for one that went wrong
 */
static long stop_trips(void)
{
    pid_t i_pid = fork();

    if (i_pid == 0) {
        for (int i_at = 0; i_at < TRIPS; i_at++) {
            raise(SIGSTOP);
        }
        _exit(0);
    }
    long i_from = now_ms();
    bool b_ok = i_pid > 0;
    for (int i_at = 0; b_ok && i_at < TRIPS; i_at++) {
        int i_status = 0;
        b_ok = waitpid(i_pid, &i_status, WUNTRACED) == i_pid
               && WIFSTOPPED(i_status) && kill(i_pid, SIGCONT) == 0;
    }
    long i_took = now_ms() - i_from;
    return collected(i_pid, b_ok) ? i_took : -1;
}

/* TRIPS children made, by fork or vfork, each ending and collected */
static long exit_trips(bool b_vfork)
{
    long i_from = now_ms();

    for (int i_at = 0; i_at < TRIPS; i_at++) {
        pid_t i_pid = b_vfork ? vfork() : fork();
        int i_status = 0;

        if (i_pid == 0) {
            _exit(7);
        }
        if (i_pid < 0 || waitpid(i_pid, &i_status, 0) != i_pid
            || !ksft_exited(i_status, 7)) {
            return -1;
        }
    }
    return now_ms() - i_from;
}

/*
 * TRIPS signals from a child, each sent when this process says go and
 * waited for in sigsuspend, with the signal blocked in between, so none
 * comes before the wait it is for
 */
static long suspend_trips(void)
{
    int arr_go[2];
    sigset_t block;
    sigset_t none;
    pid_t i_parent = getpid();

    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    sigemptyset(&none);
    signal(SIGUSR1, caught);
    sigprocmask(SIG_BLOCK, &block, NULL);
    if (pipe(arr_go) != 0) {
        return -1;
    }
    pid_t i_pid = fork();
    if (i_pid == 0) {
        char c_ch;
        for (int i_at = 0; i_at < TRIPS; i_at++) {
            if (read(arr_go[0], &c_ch, 1) != 1
                || kill(i_parent, SIGUSR1) != 0) {
                _exit(1);
            }
        }
        _exit(0);
    }
    long i_from = now_ms();
    bool b_ok = i_pid > 0;
    for (int i_at = 0; b_ok && i_at < TRIPS; i_at++) {
        s_i_caught = 0;
        b_ok = write(arr_go[1], "g", 1) == 1 && sigsuspend(&none) == -1
               && errno == EINTR && s_i_caught == SIGUSR1;
    }
    long i_took = now_ms() - i_from;
    sigprocmask(SIG_UNBLOCK, &block, NULL);
    close(arr_go[0]);
    close(arr_go[1]);
    return collected(i_pid, b_ok) ? i_took : -1;
}

/* a child that sends this process i_sig after a moment */
static pid_t send_later(int i_sig)
{
    pid_t i_parent = getpid();
    pid_t i_pid = fork();

    if (i_pid == 0) {
        ksft_sleep_ms(100);
        _exit(kill(i_parent, i_sig) == 0 ? 0 : 1);
    }
    return i_pid;
}

/*
 * IDLE_TRIPS bytes to a child asleep on a pipe, and back, this process
 * spinning meanwhile rather than sleeping: its core stays busy, so only
 * another one, idle, can run the child as it is woken
 */
static long idle_trips(void)
{
    int arr_to[2];
    int arr_back[2];
    char c_ch = 'i';

    if (pipe(arr_to) != 0 || pipe(arr_back) != 0
        || fcntl(arr_back[0], F_SETFL, O_NONBLOCK) != 0) {
        return -1;
    }
    pid_t i_pid = fork();
    if (i_pid == 0) {
        for (int i_at = 0; i_at < IDLE_TRIPS; i_at++) {
            if (read(arr_to[0], &c_ch, 1) != 1
                || write(arr_back[1], &c_ch, 1) != 1) {
                _exit(1);
            }
        }
        _exit(0);
    }
    long i_from = now_ms();
    bool b_ok = i_pid > 0;
    for (int i_at = 0; b_ok && i_at < IDLE_TRIPS; i_at++) {
        b_ok = write(arr_to[1], &c_ch, 1) == 1;
        while (b_ok && read(arr_back[0], &c_ch, 1) != 1) {
            b_ok = errno == EAGAIN && now_ms() - i_from < GIVE_UP;
        }
    }
    long i_took = now_ms() - i_from;
    for (int i_end = 0; i_end < 2; i_end++) {
        close(arr_to[i_end]);
        close(arr_back[i_end]);
    }
    return collected(i_pid, b_ok) ? i_took : -1;
}

int main(void)
{
    ksft_print_header();
    ksft_set_plan(8);

    ksft_test_result(quick("stops", stop_trips(), TRIPS_MS),
                     "a child's stop wakes its parent's wait, stopped and "
                     "continued %d times in under %d ms\n", TRIPS, TRIPS_MS);
    ksft_test_result(quick("exits", exit_trips(false), TRIPS_MS),
                     "and its exit does, %d children made and collected\n",
                     TRIPS);
    ksft_test_result(quick("vforks", exit_trips(true), TRIPS_MS),
                     "and a vfork's child ending lets its parent go at "
                     "once, %d times\n", TRIPS);
    ksft_test_result(quick("signals", suspend_trips(), TRIPS_MS),
                     "a signal ends sigsuspend as it comes, %d times\n",
                     TRIPS);

    sigset_t want;
    siginfo_t info;
    struct timespec ts = { 0, 200 * 1000000L };
    sigemptyset(&want);
    sigaddset(&want, SIGUSR2);
    sigprocmask(SIG_BLOCK, &want, NULL);
    long i_from = now_ms();
    int i_got = sigtimedwait(&want, &info, &ts);
    long i_took = now_ms() - i_from;
    ksft_test_result(i_got == -1 && errno == EAGAIN && i_took >= 200
                     && i_took < TRIPS_MS,
                     "a sigtimedwait nothing ends ends at its time\n");

    pid_t i_pid = send_later(SIGUSR2);
    ts = (struct timespec){ GIVE_UP / 1000, 0 };
    i_from = now_ms();
    i_got = sigtimedwait(&want, &info, &ts);
    i_took = now_ms() - i_from;
    ksft_test_result(i_got == SIGUSR2 && info.si_pid == i_pid
                     && quick("sigtimedwait", i_took, TRIPS_MS)
                     && collected(i_pid, true),
                     "and one a signal it waits for ends ends then\n");

    struct timespec rem = { 0, 0 };
    signal(SIGUSR1, caught);
    i_pid = send_later(SIGUSR1);
    ts = (struct timespec){ GIVE_UP / 1000, 0 };
    i_from = now_ms();
    int i_slept = nanosleep(&ts, &rem);
    i_took = now_ms() - i_from;
    ksft_test_result(i_slept == -1 && errno == EINTR
                     && quick("nanosleep", i_took, TRIPS_MS)
                     && rem.tv_sec >= GIVE_UP / 1000 - 2
                     && collected(i_pid, true),
                     "a signal cuts a nanosleep short, with the rest of "
                     "its time left\n");

    cpu_set_t set;
    bool b_cores = sched_getaffinity(0, sizeof set, &set) == 0
                   && CPU_COUNT(&set) > 1;
    if (!b_cores) {
        ksft_print_msg("one core, and no other to sit idle\n");
    }
    ksft_test_result(!b_cores || quick("woken on an idle core", idle_trips(),
                                       IDLE_MS),
                     "a thread woken while a core sits idle runs there at "
                     "once, %d times in under %d ms\n", IDLE_TRIPS, IDLE_MS);
    ksft_finished();
}
