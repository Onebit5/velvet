// SPDX-License-Identifier: GPL-2.0-only
/*
 * tools/testing/selftests/net/woken.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * a poll of a socket woken by the network: datagrams to the machine's
 * own address there and back a hundred times, a connection arriving at
 * a listener and bytes arriving on it. the interface is given an
 * address for it and put back as it was at the end. this test is
 * installed so only root may run it.
 */

#include "../kselftest.h"

#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#define HERE      0x0a00020f    /* 10.0.2.15, the address qemu gives */
#define MASK      0xffffff00
#define TRIPS     100
#define TRIPS_MS  1000          /* half the least a 10 ms slice a hop takes */
#define GIVE_UP   5000          /* a wait nothing wakes fails, not hangs */

static struct ifreq named(void)
{
    struct ifreq req;

    memset(&req, 0, sizeof req);
    strcpy(req.ifr_name, "eth0");
    return req;
}

static bool set_addr(int i_fd, unsigned long u_cmd, uint32_t u_ip)
{
    struct ifreq req = named();
    struct sockaddr_in *p_in = (struct sockaddr_in *)&req.ifr_addr;

    p_in->sin_family = AF_INET;
    p_in->sin_addr.s_addr = u_ip;
    return ioctl(i_fd, u_cmd, &req) == 0;
}

static bool set_flags(int i_fd, short i_flags)
{
    struct ifreq req = named();

    req.ifr_flags = i_flags;
    return ioctl(i_fd, SIOCSIFFLAGS, &req) == 0;
}

static long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static struct sockaddr_in at_port(uint16_t u_port)
{
    return (struct sockaddr_in){ .sin_family = AF_INET,
                                 .sin_port = htons(u_port),
                                 .sin_addr = { htonl(HERE) } };
}

/* a socket of a kind, bound to a port of this machine's address */
static int bound(int i_type, uint16_t u_port)
{
    struct sockaddr_in here = at_port(u_port);
    int i_fd = socket(AF_INET, i_type, 0);

    if (i_fd >= 0 && bind(i_fd, (struct sockaddr *)&here, sizeof here) != 0) {
        close(i_fd);
        return -1;
    }
    return i_fd;
}

/* until i_fd has what i_events asks for: false when nothing came */
static bool wait_for(int i_fd, short i_events)
{
    struct pollfd one = { .fd = i_fd, .events = i_events };

    return poll(&one, 1, GIVE_UP) == 1 && (one.revents & i_events);
}

/*
 * TRIPS datagrams from i_mine to the port of i_yours and back, a child
 * answering on i_yours, each side asleep in poll until its datagram
 * comes: how long they took in ms, or -1 for a trip that went wrong
 */
static long datagram_trips(int i_mine, uint16_t u_mine, int i_yours,
                           uint16_t u_yours)
{
    struct sockaddr_in to_mine = at_port(u_mine);
    struct sockaddr_in to_yours = at_port(u_yours);
    char c_ch = 'd';
    pid_t i_pid = fork();

    if (i_pid == 0) {
        for (int i_at = 0; i_at < TRIPS; i_at++) {
            if (!wait_for(i_yours, POLLIN)
                || recv(i_yours, &c_ch, 1, 0) != 1
                || sendto(i_yours, &c_ch, 1, 0, (struct sockaddr *)&to_mine,
                          sizeof to_mine) != 1) {
                _exit(1);
            }
        }
        _exit(0);
    }
    long i_from = now_ms();
    bool b_ok = i_pid > 0;
    for (int i_at = 0; b_ok && i_at < TRIPS; i_at++) {
        b_ok = sendto(i_mine, &c_ch, 1, 0, (struct sockaddr *)&to_yours,
                      sizeof to_yours) == 1
               && wait_for(i_mine, POLLIN) && recv(i_mine, &c_ch, 1, 0) == 1;
    }
    long i_took = now_ms() - i_from;
    int i_status = 0;
    if (i_pid > 0) {
        if (!b_ok) {
            kill(i_pid, SIGKILL);
        }
        waitpid(i_pid, &i_status, 0);
    }
    if (!b_ok || i_took >= TRIPS_MS) {
        ksft_print_msg("%d datagram round trips took %ld ms\n", TRIPS,
                       i_took);
    }
    return (b_ok && ksft_exited(i_status, 0)) ? i_took : -1;
}

int main(void)
{
    ksft_print_header();
    ksft_set_plan(5);

    int i_ctl = socket(AF_INET, SOCK_DGRAM, 0);
    bool b_up = i_ctl >= 0 && set_flags(i_ctl, IFF_UP)
                && set_addr(i_ctl, SIOCSIFADDR, htonl(HERE))
                && set_addr(i_ctl, SIOCSIFNETMASK, htonl(MASK));
    ksft_test_result(b_up, "the interface is up, with an address\n");

    int i_mine = bound(SOCK_DGRAM, 7101);
    int i_yours = bound(SOCK_DGRAM, 7102);
    long i_took = (i_mine >= 0 && i_yours >= 0)
                  ? datagram_trips(i_mine, 7101, i_yours, 7102) : -1;
    ksft_test_result(i_took >= 0 && i_took < TRIPS_MS,
                     "a datagram wakes a poll of the socket it comes to, "
                     "there and back %d times in under %d ms\n", TRIPS,
                     TRIPS_MS);
    close(i_mine);
    close(i_yours);

    /*
     * a connection, and a byte on it, from a child: the listener's poll
     * is woken as the connection is made, and the poll of the one
     * accepted as the byte comes
     */
    int i_listener = bound(SOCK_STREAM, 7103);
    bool b_listening = i_listener >= 0 && listen(i_listener, 1) == 0;
    pid_t i_pid = b_listening ? fork() : -1;
    if (i_pid == 0) {
        struct sockaddr_in to = at_port(7103);
        int i_fd = socket(AF_INET, SOCK_STREAM, 0);
        bool b_sent = connect(i_fd, (struct sockaddr *)&to, sizeof to) == 0
                      && (ksft_sleep_ms(100), send(i_fd, "s", 1, 0) == 1);
        ksft_sleep_ms(GIVE_UP);
        _exit(b_sent ? 0 : 1);
    }
    bool b_came = b_listening && wait_for(i_listener, POLLIN);
    int i_conn = b_came ? accept(i_listener, NULL, NULL) : -1;
    ksft_test_result(i_conn >= 0,
                     "a connection made wakes a poll of the listener\n");
    char c_ch = 0;
    ksft_test_result(i_conn >= 0 && wait_for(i_conn, POLLIN)
                     && recv(i_conn, &c_ch, 1, 0) == 1 && c_ch == 's',
                     "and a byte on it a poll of the connection\n");
    if (i_pid > 0) {
        kill(i_pid, SIGKILL);
        waitpid(i_pid, NULL, 0);
    }
    close(i_conn);
    close(i_listener);

    /* put back as it was, for the tests that expect no network */
    ksft_test_result(i_ctl >= 0 && set_addr(i_ctl, SIOCSIFADDR, 0)
                     && set_flags(i_ctl, 0),
                     "and the interface taken down again\n");
    close(i_ctl);
    ksft_finished();
}
