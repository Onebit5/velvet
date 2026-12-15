// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/fs/woken.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * poll and select woken by what they wait for: a byte through a pipe, a
 * fifo and a pty, a terminal's modes changing, a signal, and the time.
 * a hundred round trips take a moment when every wait is woken, and at
 * least two seconds when every wait sleeps a 10 ms slice before looking
 * again, which a clock with a 10 ms tick cannot see in one trip.
 */

#include "../kselftest.h"

#include <poll.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <termios.h>

#define TRIPS    100
#define TRIPS_MS 1000           /* half the least a slice a hop would take */
#define GIVE_UP  5000           /* a wait nothing wakes fails, not hangs */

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

/* until i_fd may be read, by poll or by select: false when nothing came */
static bool wait_in(int i_fd, bool b_select)
{
    if (b_select) {
        fd_set reads;
        struct timeval tv = { GIVE_UP / 1000, 0 };

        FD_ZERO(&reads);
        FD_SET(i_fd, &reads);
        return select(i_fd + 1, &reads, NULL, NULL, &tv) == 1
               && FD_ISSET(i_fd, &reads);
    }
    struct pollfd one = { .fd = i_fd, .events = POLLIN };
    return poll(&one, 1, GIVE_UP) == 1 && (one.revents & POLLIN);
}

/*
 * TRIPS round trips of a byte between this process and a child: this one
 * sends on i_out and waits on i_in, the child waits on i_child_in and
 * answers on i_child_out. how long they took in ms, or -1 for a trip
 * that went wrong
 */
static long round_trips(int i_out, int i_in, int i_child_in, int i_child_out,
                        bool b_select)
{
    char c_ch = 'x';
    pid_t i_pid = fork();

    if (i_pid == 0) {
        for (int i_at = 0; i_at < TRIPS; i_at++) {
            if (!wait_in(i_child_in, b_select)
                || read(i_child_in, &c_ch, 1) != 1
                || write(i_child_out, &c_ch, 1) != 1) {
                _exit(1);
            }
        }
        _exit(0);
    }
    long i_from = now_ms();
    bool b_ok = i_pid > 0;
    for (int i_at = 0; b_ok && i_at < TRIPS; i_at++) {
        b_ok = write(i_out, &c_ch, 1) == 1 && wait_in(i_in, b_select)
               && read(i_in, &c_ch, 1) == 1;
    }
    long i_took = now_ms() - i_from;
    int i_status = 0;
    if (i_pid > 0) {
        if (!b_ok) {
            kill(i_pid, SIGKILL);
        }
        waitpid(i_pid, &i_status, 0);
    }
    return (b_ok && ksft_exited(i_status, 0)) ? i_took : -1;
}

static bool quick(long i_took)
{
    if (i_took < 0 || i_took >= TRIPS_MS) {
        ksft_print_msg("%d round trips took %ld ms\n", TRIPS, i_took);
    }
    return i_took >= 0 && i_took < TRIPS_MS;
}

/* a pty, its slave open, both ends set as raw or as a line at a time */
static bool pty_pair(int *p_master, int *p_slave, bool b_raw)
{
    struct termios mode;

    *p_master = posix_openpt(O_RDWR | O_NOCTTY);
    if (*p_master < 0 || grantpt(*p_master) != 0
        || unlockpt(*p_master) != 0) {
        return false;
    }
    *p_slave = open(ptsname(*p_master), O_RDWR | O_NOCTTY);
    if (*p_slave < 0 || tcgetattr(*p_slave, &mode) != 0) {
        return false;
    }
    if (b_raw) {
        cfmakeraw(&mode);
    } else {
        mode.c_lflag |= ICANON;
        mode.c_lflag &= ~(tcflag_t)ECHO;
    }
    return tcsetattr(*p_slave, TCSANOW, &mode) == 0;
}

int main(void)
{
    int arr_to[2];
    int arr_back[2];
    char arr_fifo[2][64];

    ksft_print_header();
    ksft_set_plan(8);

    pipe(arr_to);
    pipe(arr_back);
    ksft_test_result(quick(round_trips(arr_to[1], arr_back[0], arr_to[0],
                                       arr_back[1], false)),
                     "a byte down a pipe wakes a poll of it, there and "
                     "back %d times in under %d ms\n", TRIPS, TRIPS_MS);
    ksft_test_result(quick(round_trips(arr_to[1], arr_back[0], arr_to[0],
                                       arr_back[1], true)),
                     "and a select of it\n");
    for (int i_end = 0; i_end < 2; i_end++) {
        close(arr_to[i_end]);
        close(arr_back[i_end]);
    }

    /* a fifo each way, both ends opened here, before the child */
    for (int i_way = 0; i_way < 2; i_way++) {
        snprintf(arr_fifo[i_way], sizeof arr_fifo[i_way],
                 "/tmp/woken-%d-%d", (int)getpid(), i_way);
        mkfifo(arr_fifo[i_way], 0600);
        arr_to[i_way] = open(arr_fifo[i_way], O_RDWR);
    }
    ksft_test_result(quick(round_trips(arr_to[0], arr_to[1], arr_to[0],
                                       arr_to[1], false)),
                     "the same through a fifo\n");
    for (int i_way = 0; i_way < 2; i_way++) {
        close(arr_to[i_way]);
        unlink(arr_fifo[i_way]);
    }

    int i_master = -1;
    int i_slave = -1;
    bool b_pty = pty_pair(&i_master, &i_slave, true);
    ksft_test_result(b_pty && quick(round_trips(i_master, i_master, i_slave,
                                                i_slave, false)),
                     "and through a pty, from its master to its slave and "
                     "back\n");
    close(i_master);
    close(i_slave);

    /*
     * half a line is not there to read until ICANON goes off, and a
     * child asleep in poll for it is woken by the change of modes
     */
    b_pty = pty_pair(&i_master, &i_slave, false);
    pid_t i_pid = b_pty ? fork() : -1;
    if (i_pid == 0) {
        _exit(wait_in(i_slave, false) ? 0 : 1);
    }
    struct termios mode;
    int i_status = 0;
    bool b_half = i_pid > 0 && write(i_master, "half", 4) == 4;
    ksft_sleep_ms(100);
    if (b_half && tcgetattr(i_slave, &mode) == 0) {
        mode.c_lflag &= ~(tcflag_t)ICANON;
        mode.c_cc[VMIN] = 1;
        mode.c_cc[VTIME] = 0;
        b_half = tcsetattr(i_slave, TCSANOW, &mode) == 0;
    }
    if (i_pid > 0) {
        waitpid(i_pid, &i_status, 0);
    }
    ksft_test_result(b_half && ksft_exited(i_status, 0),
                     "a poll of a terminal with half a line typed is woken "
                     "by ICANON going off\n");
    close(i_master);
    close(i_slave);

    /* a poll of nothing at all, which only a signal ends */
    signal(SIGUSR1, caught);
    pid_t i_parent = getpid();
    i_pid = fork();
    if (i_pid == 0) {
        ksft_sleep_ms(100);
        kill(i_parent, SIGUSR1);
        _exit(0);
    }
    ksft_test_result(poll(NULL, 0, -1) == -1 && errno == EINTR
                     && s_i_caught == SIGUSR1,
                     "a poll of no descriptors waits until a signal\n");
    waitpid(i_pid, NULL, 0);

    pipe(arr_to);
    struct pollfd empty = { .fd = arr_to[0], .events = POLLIN };
    long i_from = now_ms();
    int i_ready = poll(&empty, 1, 200);
    long i_took = now_ms() - i_from;
    ksft_test_result(i_ready == 0 && i_took >= 200 && i_took < 1000,
                     "a poll nothing wakes ends at its deadline\n");

    /* and a write from another process, while this one sleeps, wakes it */
    i_pid = fork();
    if (i_pid == 0) {
        ksft_sleep_ms(100);
        _exit(write(arr_to[1], "w", 1) == 1 ? 0 : 1);
    }
    i_from = now_ms();
    i_ready = poll(&empty, 1, GIVE_UP);
    i_took = now_ms() - i_from;
    waitpid(i_pid, &i_status, 0);
    ksft_test_result(i_ready == 1 && (empty.revents & POLLIN)
                     && i_took < GIVE_UP && ksft_exited(i_status, 0),
                     "and one a write wakes ends at the write\n");
    close(arr_to[0]);
    close(arr_to[1]);
    ksft_finished();
}
