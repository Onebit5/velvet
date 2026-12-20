// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/drivers/woken.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * a terminal's reads and writes woken by what they wait for: a byte for
 * a read with VTIME, ICANON going off for a read with half a line typed,
 * and room for a write. a hundred round trips through a pty take a
 * moment when every wait is woken, and at least a second when a timed
 * read sleeps a 10 ms slice before looking again.
 */

#include "../kselftest.h"

#include <termios.h>

#define TRIPS    100
#define TRIPS_MS 1000           /* a 10 ms slice a trip would take */
#define GIVE_UP  5000           /* a wait nothing wakes fails, not hangs */

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/*
 * a pty, its slave open, raw with VMIN and VTIME as given, or a line at
 * a time with no echo when u_min is -1
 */
static bool pty_pair(int *p_master, int *p_slave, int i_min, int i_time)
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
    if (i_min >= 0) {
        cfmakeraw(&mode);
        mode.c_cc[VMIN] = (cc_t)i_min;
        mode.c_cc[VTIME] = (cc_t)i_time;
    } else {
        mode.c_lflag |= ICANON;
        mode.c_lflag &= ~(tcflag_t)ECHO;
    }
    return tcsetattr(*p_slave, TCSANOW, &mode) == 0;
}

static void pty_close(int i_master, int i_slave)
{
    close(i_master);
    close(i_slave);
}

/* a child's end, collected: whether it exited with 0 */
static bool collected(pid_t i_pid)
{
    int i_status = 0;

    return i_pid > 0 && waitpid(i_pid, &i_status, 0) == i_pid
           && ksft_exited(i_status, 0);
}

/*
 * TRIPS bytes from the master to a child reading the slave with VTIME
 * set, long enough that only the byte ends each read, and back: how long
 * they took in ms, or -1 for one that went wrong
 */
static long timed_trips(int i_master, int i_slave)
{
    char c_ch = 't';
    pid_t i_pid = fork();

    if (i_pid == 0) {
        for (int i_at = 0; i_at < TRIPS; i_at++) {
            if (read(i_slave, &c_ch, 1) != 1
                || write(i_slave, &c_ch, 1) != 1) {
                _exit(1);
            }
        }
        _exit(0);
    }
    long i_from = now_ms();
    bool b_ok = i_pid > 0;
    for (int i_at = 0; b_ok && i_at < TRIPS; i_at++) {
        b_ok = write(i_master, &c_ch, 1) == 1
               && read(i_master, &c_ch, 1) == 1;
    }
    long i_took = now_ms() - i_from;
    if (!b_ok && i_pid > 0) {
        kill(i_pid, SIGKILL);
    }
    if (!collected(i_pid) || !b_ok || i_took >= TRIPS_MS) {
        ksft_print_msg("%d round trips took %ld ms\n", TRIPS, i_took);
        return -1;
    }
    return i_took;
}

int main(void)
{
    int i_master = -1;
    int i_slave = -1;
    char arr_buf[64];

    ksft_print_header();
    ksft_set_plan(4);

    bool b_pty = pty_pair(&i_master, &i_slave, 0, GIVE_UP / 100);
    ksft_test_result(b_pty && timed_trips(i_master, i_slave) >= 0,
                     "a byte ends a read with VTIME as it comes, there and "
                     "back %d times in under %d ms\n", TRIPS, TRIPS_MS);
    pty_close(i_master, i_slave);

    b_pty = pty_pair(&i_master, &i_slave, 0, 3);
    long i_from = now_ms();
    ssize_t sz_got = b_pty ? read(i_slave, arr_buf, sizeof arr_buf) : -1;
    long i_took = now_ms() - i_from;
    ksft_test_result(sz_got == 0 && i_took >= 300 && i_took < TRIPS_MS,
                     "and one nothing comes for ends at its time\n");
    pty_close(i_master, i_slave);

    /*
     * half a line is not there to read until ICANON goes off, and a
     * child asleep in a read of it is woken by the change of modes
     */
    b_pty = pty_pair(&i_master, &i_slave, -1, 0);
    pid_t i_pid = b_pty ? fork() : -1;
    if (i_pid == 0) {
        alarm(GIVE_UP / 1000);
        _exit(read(i_slave, arr_buf, sizeof arr_buf) == 4 ? 0 : 1);
    }
    struct termios mode;
    bool b_half = i_pid > 0 && write(i_master, "half", 4) == 4;
    ksft_sleep_ms(100);
    if (b_half && tcgetattr(i_slave, &mode) == 0) {
        mode.c_lflag &= ~(tcflag_t)ICANON;
        mode.c_cc[VMIN] = 1;
        mode.c_cc[VTIME] = 0;
        b_half = tcsetattr(i_slave, TCSANOW, &mode) == 0;
    }
    ksft_test_result(collected(i_pid) && b_half,
                     "a read of a terminal with half a line typed is woken "
                     "by ICANON going off\n");
    pty_close(i_master, i_slave);

    /*
     * the slave written to until there is no room, and a child asleep
     * writing more: what the master reads makes room, which wakes it
     */
    b_pty = pty_pair(&i_master, &i_slave, 1, 0);
    memset(arr_buf, 'r', sizeof arr_buf);
    bool b_full = b_pty && fcntl(i_slave, F_SETFL, O_NONBLOCK) == 0;
    while (b_full && write(i_slave, arr_buf, sizeof arr_buf) > 0) {
    }
    b_full = b_full && errno == EAGAIN && fcntl(i_slave, F_SETFL, 0) == 0;
    i_pid = b_full ? fork() : -1;
    if (i_pid == 0) {
        alarm(GIVE_UP / 1000);
        _exit(write(i_slave, arr_buf, sizeof arr_buf) > 0 ? 0 : 1);
    }
    int i_status = 0;
    pid_t i_done = 0;
    bool b_drained = i_pid > 0 && fcntl(i_master, F_SETFL, O_NONBLOCK) == 0;
    ksft_sleep_ms(100);
    i_from = now_ms();
    while (b_drained && i_done == 0 && now_ms() - i_from < GIVE_UP) {
        while (read(i_master, arr_buf, sizeof arr_buf) > 0) {
        }
        i_done = waitpid(i_pid, &i_status, WNOHANG);
        ksft_sleep_ms(10);
    }
    if (i_pid > 0 && i_done == 0) {
        kill(i_pid, SIGKILL);
        waitpid(i_pid, &i_status, 0);
    }
    ksft_test_result(i_done == i_pid && ksft_exited(i_status, 0),
                     "a write with no room is woken by a read making some\n");
    pty_close(i_master, i_slave);
    ksft_finished();
}
