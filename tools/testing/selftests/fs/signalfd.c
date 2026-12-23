// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/fs/signalfd.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * signalfd: the blocked signals of a set taken by reading, who sent
 * each, its set changed, several in one read, a read and a poll woken
 * by another process's kill, a child's end, a forked child reading its
 * own, and what may not be asked of it.
 */

#include "../kselftest.h"

#include <poll.h>
#include <sys/signalfd.h>

#define GIVE_UP 5000

static char s_arr_proc[64];

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static sigset_t set_of(int i_one, int i_two)
{
    sigset_t set;
    sigemptyset(&set);
    if (i_one != 0) {
        sigaddset(&set, i_one);
    }
    if (i_two != 0) {
        sigaddset(&set, i_two);
    }
    return set;
}

static bool pending(int i_sig)
{
    sigset_t set;
    sigpending(&set);
    return sigismember(&set, i_sig) == 1;
}

/* how many signals one read took into p_info, -1 for none */
static int took(int i_fd, struct signalfd_siginfo *p_info, size_t sz_room)
{
    ssize_t i_len = read(i_fd, p_info, sz_room * sizeof *p_info);
    return (i_len < 0) ? -1 : (int)(i_len / (ssize_t)sizeof *p_info);
}

int main(void)
{
    struct signalfd_siginfo arr_info[4];
    char arr_link[64] = "";

    ksft_print_header();
    ksft_set_plan(11);

    sigset_t both = set_of(SIGUSR1, SIGUSR2);
    sigset_t one = set_of(SIGUSR1, 0);
    sigprocmask(SIG_BLOCK, &both, NULL);
    int i_fd = signalfd(-1, &one, SFD_NONBLOCK | SFD_CLOEXEC);
    ksft_test_result(i_fd >= 0 && took(i_fd, arr_info, 4) == -1
                     && errno == EAGAIN
                     && (fcntl(i_fd, F_GETFD) & FD_CLOEXEC),
                     "made on a set with none pending, a read is EAGAIN\n");

    kill(getpid(), SIGUSR1);
    struct pollfd watch = { .fd = i_fd, .events = POLLIN };
    bool b_polled = poll(&watch, 1, 0) == 1 && watch.revents == POLLIN;
    ksft_test_result(b_polled && took(i_fd, arr_info, 4) == 1
                     && arr_info[0].ssi_signo == SIGUSR1
                     && arr_info[0].ssi_pid == (uint32_t)getpid()
                     && arr_info[0].ssi_uid == (uint32_t)getuid()
                     && arr_info[0].ssi_code == SI_USER
                     && !pending(SIGUSR1),
                     "one raised polls ready, and a read takes it, with "
                     "who sent it\n");

    kill(getpid(), SIGUSR2);
    ksft_test_result(took(i_fd, arr_info, 4) == -1 && errno == EAGAIN
                     && pending(SIGUSR2),
                     "one not in its set is not taken, and stays pending\n");

    sigset_t two = set_of(SIGUSR2, 0);
    ksft_test_result(signalfd(i_fd, &two, 0) == i_fd
                     && took(i_fd, arr_info, 4) == 1
                     && arr_info[0].ssi_signo == SIGUSR2,
                     "its set changed, it takes the other\n");

    signalfd(i_fd, &both, 0);
    kill(getpid(), SIGUSR2);
    kill(getpid(), SIGUSR1);
    ksft_test_result(took(i_fd, arr_info, 4) == 2
                     && arr_info[0].ssi_signo == SIGUSR1
                     && arr_info[1].ssi_signo == SIGUSR2,
                     "a read takes as many as are pending, lowest first\n");

    /* blocking now: a child kills its parent a moment later */
    int i_wait = signalfd(-1, &both, 0);
    pid_t i_pid = fork();
    if (i_pid == 0) {
        usleep(50000);
        kill(getppid(), SIGUSR1);
        _exit(0);
    }
    long l_start = now_ms();
    int i_got = took(i_wait, arr_info, 4);
    long l_took = now_ms() - l_start;
    waitpid(i_pid, NULL, 0);
    ksft_test_result(i_got == 1 && arr_info[0].ssi_signo == SIGUSR1
                     && arr_info[0].ssi_pid == (uint32_t)i_pid
                     && l_took < 1000,
                     "a read waits for another process's kill, %ld ms\n",
                     l_took);

    i_pid = fork();
    if (i_pid == 0) {
        usleep(50000);
        kill(getppid(), SIGUSR2);
        _exit(0);
    }
    watch.fd = i_wait;
    l_start = now_ms();
    int i_ready = poll(&watch, 1, GIVE_UP);
    l_took = now_ms() - l_start;
    waitpid(i_pid, NULL, 0);
    ksft_test_result(i_ready == 1 && watch.revents == POLLIN && l_took < 1000
                     && took(i_wait, arr_info, 4) == 1
                     && arr_info[0].ssi_signo == SIGUSR2,
                     "and so does a poll, %ld ms\n", l_took);

    sigset_t child = set_of(SIGCHLD, 0);
    sigprocmask(SIG_BLOCK, &child, NULL);
    int i_ends = signalfd(-1, &child, 0);
    i_pid = fork();
    if (i_pid == 0) {
        _exit(7);
    }
    i_got = took(i_ends, arr_info, 4);
    waitpid(i_pid, NULL, 0);
    ksft_test_result(i_got == 1 && arr_info[0].ssi_signo == SIGCHLD
                     && arr_info[0].ssi_code == CLD_EXITED
                     && arr_info[0].ssi_pid == (uint32_t)i_pid
                     && arr_info[0].ssi_status == 7,
                     "a child's end, with how it ended\n");

    i_pid = fork();
    if (i_pid == 0) {
        kill(getpid(), SIGUSR1);
        _exit(took(i_fd, arr_info, 4) == 1
              && arr_info[0].ssi_signo == SIGUSR1
              && arr_info[0].ssi_pid == (uint32_t)getpid() ? 0 : 1);
    }
    int i_status = 0;
    waitpid(i_pid, &i_status, 0);
    ksft_test_result(WIFEXITED(i_status) && WEXITSTATUS(i_status) == 0
                     && took(i_fd, arr_info, 4) == -1 && errno == EAGAIN,
                     "a forked child reading it takes its own, not "
                     "its parent's\n");

    sigset_t kill_too = set_of(SIGKILL, SIGUSR1);
    int i_plain = open("/dev/null", O_RDONLY);
    ksft_test_result(read(i_fd, arr_info, 100) == -1 && errno == EINVAL
                     && signalfd(-1, &one, 0x10) == -1 && errno == EINVAL
                     && syscall(SYS_signalfd4, -1, &one, 4, 0) == -1
                     && errno == EINVAL
                     && signalfd(i_plain, &one, 0) == -1 && errno == EINVAL
                     && signalfd(9999, &one, 0) == -1 && errno == EBADF
                     && signalfd(-1, &kill_too, 0) >= 0,
                     "a short read, other flags, a set not 8 bytes long or "
                     "another file are refused, SIGKILL left out\n");

    snprintf(s_arr_proc, sizeof s_arr_proc, "/proc/self/fd/%d", i_fd);
    ssize_t i_len = readlink(s_arr_proc, arr_link, sizeof arr_link - 1);
    arr_link[(i_len > 0) ? i_len : 0] = '\0';
    ksft_test_result(ksft_streq(arr_link, "anon_inode:[signalfd]"),
                     "its link in /proc names it: %s\n", arr_link);
    ksft_finished();
}
