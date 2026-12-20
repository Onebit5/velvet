// SPDX-License-Identifier: GPL-2.0-only
/*
 * net/netif.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the interface: the one place that knows both card and stack.
 */

#include <velvet/netif.h>
#include <velvet/ether.h>
#include <velvet/ip.h>
#include "icmp.h"
#include "udp.h"
#include <velvet/socket.h>
#include <velvet/tcp.h>
#include <velvet/e1000.h>
#include <velvet/pit.h>
#include <velvet/string.h>
#include <velvet/kprintf.h>
#include <velvet/spinlock.h>
#include <velvet/sched.h>
#include <velvet/thread.h>

/* NOTE: everything this file *calls* is checked against packets built from the rfcs. */

/*
 * up is the interface's own state, which a program sets: an interface
 * that is down neither sends nor hears. an address of 0 is an interface
 * with none yet, which can still broadcast and must still hear what is
 * sent to the address it is about to be given
 */
static bool up;
static ipv4 my_ip, my_mask;
static ipv4 my_router;

static struct arp_cache cache;

/* the interface's state, which the poll thread writes and the calls read. */
static struct spinlock net_lock = SPINLOCK("net", LOCK_RANK_DEVICE);

/* one buffer for building, one for receiving. */
static uint8_t out_frame[ETHER_HEADER_LEN + ETHER_MTU];
static uint8_t in_frame[2048];

bool net_is_up(void)
{
    return up;
}
ipv4 net_address(void)
{
    return my_ip;
}
ipv4 net_netmask(void)
{
    return my_mask;
}
const struct mac *net_mac(void)
{
    return e1000_mac();
}
bool net_present(void)
{
    return e1000_present();
}

bool net_set_up(bool b_up)
{
    if (!e1000_present()) {
        return false;
    }
    uint64_t flags = spin_lock_irq(&net_lock);
    up = b_up;
    arp_cache_reset(&cache);
    spin_unlock_irq(&net_lock, flags);
    return true;
}

void net_set_address(ipv4 u_ip, ipv4 u_mask)
{
    uint64_t flags = spin_lock_irq(&net_lock);
    my_ip = u_ip;
    my_mask = u_mask;
    arp_cache_reset(&cache);
    spin_unlock_irq(&net_lock, flags);
}

void net_set_router(ipv4 u_router)
{
    uint64_t flags = spin_lock_irq(&net_lock);
    my_router = u_router;
    spin_unlock_irq(&net_lock, flags);
}

/* every machine on the wire: the one broadcast, or this network's own */
bool net_is_broadcast(ipv4 u_to)
{
    return u_to == 0xffffffff
           || (my_ip != 0 && my_mask != 0 && my_mask != 0xffffffff
               && u_to == (my_ip | ~my_mask));
}

/*
 * the machine a datagram for u_to is handed to on the wire: u_to itself
 * on this network, the router for anywhere else, or 0 for nowhere. with
 * no address there is no network to be on and nothing is anywhere
 */
static ipv4 hop_for(ipv4 u_to)
{
    return (my_ip == 0) ? 0 : ip_next_hop(u_to, my_ip, my_mask, my_router);
}

bool net_reachable(ipv4 u_to)
{
    return up && (net_is_broadcast(u_to) || (my_ip != 0 && u_to == my_ip)
                  || hop_for(u_to) != 0);
}

/* the receive path, needed by the send path, see the loopback note in net_send_ip. */
static void got_ip(const uint8_t *p, size_t len);


static bool send_frame(const struct mac *to, uint16_t type,
                       const void *payload, size_t len)
{
    /*
     * FIXME: this buffer is one for the whole machine, and so are the two
     * static datagrams the callers build into (net_send_ip and
     * net_socket_send each declare one). two processes sending at once on
     * two cores assemble into the same bytes: a frame can leave carrying
     * one program's header and another program's payload, and a short
     * datagram written over a long one leaves the long one's tail in
     * place. nothing on this path takes a lock, which is deliberate in
     * net_socket_send, the socket table is locked and the buffers it
     * feeds are not. one transmit lock across build and send, or a
     * buffer per core, makes a frame one unit again.
     */
    if (len > ETHER_MTU) {
        return false;
    }
    size_t at = ether_build(out_frame, to, e1000_mac(), type);
    memcpy(out_frame + at, payload, len);

    if (!e1000_send(out_frame, at + len)) {
        return false;
    }
    return true;
}

bool net_arp_request(ipv4 who)
{
    if (!up || my_ip == 0) {
        return false;
    }
    uint8_t p[ARP_PACKET_LEN];
    arp_build(p, ARP_REQUEST, e1000_mac(), my_ip, &MAC_ZERO, who);

    return send_frame(&MAC_BROADCAST, ETHERTYPE_ARP, p, sizeof p);
}

/*
 * a table of connections rather than a list, for the same reason the
 * socket table is one: this runs on a poll thread and is read by the
 * calls a program makes, and a fixed table with a lock over it has no
 * allocation to get wrong at either end.
 *
 * four of them, and that is not a small number here, each carries
 * eight kilobytes of buffers, so the table is a third of a megabyte of
 * static memory. that is the honest cost of a protocol that must keep
 * what it has said until the other end confirms it
 */
static struct tcp_conn conns[TCP_CONN_MAX];
static uint16_t next_port = 40000;

/*
 * the queues of the connections, and of the datagram and ping sockets
 * further down, kept beside their tables rather than in them: a slot is
 * cleared whole when it is used again, and a queue must never be cleared
 * with somebody on it. one waiting on a slot that has since become
 * another's is woken for nothing, and looks again
 */
static struct waitq s_arr_conn_queues[TCP_CONN_MAX];
static struct waitq s_arr_socket_queues[SOCKET_MAX];
static struct waitq s_arr_ping_queues[SOCKET_MAX];

/*
 * and the stack's own, woken when it comes to have what a socket may be
 * waiting for it to have: an address learned, which a datagram for that
 * next hop waits for, and a connection's slot free again, which a
 * listener that found none waits for
 */
static struct waitq s_stack_queue;

struct waitq *net_stack_queue(void)
{
    return &s_stack_queue;
}

struct waitq *net_queue(int i_handle)
{
    if (i_handle >= TCP_HANDLE_BASE) {
        int i_at = i_handle - TCP_HANDLE_BASE;
        return (i_at < TCP_CONN_MAX) ? &s_arr_conn_queues[i_at] : NULL;
    }
    if (i_handle >= PING_HANDLE_BASE) {
        int i_at = i_handle - PING_HANDLE_BASE;
        return (i_at < SOCKET_MAX) ? &s_arr_ping_queues[i_at] : NULL;
    }
    return (i_handle >= 0 && i_handle < SOCKET_MAX)
           ? &s_arr_socket_queues[i_handle] : NULL;
}

/*
 * what a waiter on a connection looks at: its state, why it ended, the
 * bytes come in and the room to write more. a segment or a tick that
 * moves none of it wakes nobody
 */
struct seen {
    enum tcp_state e_state;
    int i_errno;
    size_t sz_in;
    size_t sz_room;
};

static struct seen seen_of(const struct tcp_conn *c)
{
    return (struct seen){ c->state, c->i_errno, tcp_readable(c),
                          tcp_writable(c) };
}

static void wake_if_moved(const struct tcp_conn *c, struct seen was)
{
    struct seen now = seen_of(c);
    if (now.e_state != was.e_state || now.i_errno != was.i_errno
        || now.sz_in != was.sz_in || now.sz_room != was.sz_room) {
        waitq_wake_all(&s_arr_conn_queues[c - conns]);
    }
    if (now.e_state == TCP_CLOSED && was.e_state != TCP_CLOSED) {
        waitq_wake_all(&s_stack_queue);
    }
}

/* one buffer for building segments, on the poll thread */
static uint8_t tcp_out[TCP_HEADER_MIN + TCP_MSS];

static struct tcp_conn *find_conn(ipv4 from, uint16_t from_port,
                                  uint16_t to_port)
{
    struct tcp_conn *listening = NULL;

    for (int i = 0; i < TCP_CONN_MAX; i++) {
        struct tcp_conn *c = &conns[i];
        if (c->state == TCP_CLOSED) {
            continue;
        }
        if (c->local_port != to_port) {
            continue;
        }
        if (c->state == TCP_LISTEN) {
            listening = c;
            continue;
        }
        if (c->remote == from && c->remote_port == from_port) {
            return c;
        }
    }
    /*
     * an established connection is preferred over a listening one, which
     * is why the whole table is walked before this is returned: a
     * segment belonging to a live connection must never be handed to
     * the listener on the same port
     */
    return listening;
}

static void net_wake(void);

static void got_tcp(ipv4 from, ipv4 to, const uint8_t *p, size_t len)
{
    struct tcp_segment seg;
    if (!tcp_parse(p, len, from, to, &seg)) {
        return;
    }

    struct tcp_conn *c = find_conn(from, seg.from_port, seg.to_port);
    if (c == NULL) {
        /*
         * nobody is listening. the right answer is a reset, so the other
         * end finds out now rather than retrying for a minute, and it
         * is built by hand because there is no connection to build it
         * from
         */
        if (!(seg.flags & TCP_RST)) {
            size_t n = tcp_build(tcp_out, to, from, seg.to_port,
                                 seg.from_port, seg.ack,
                                 seg.seq + seg.payload_len
                                     + ((seg.flags & TCP_SYN) ? 1 : 0),
                                 TCP_RST | TCP_ACK, 0, NULL, 0);
            net_send_ip(from, IP_PROTO_TCP, tcp_out, n);
        }
        return;
    }

    if (c->state == TCP_LISTEN) {
        /*
         * the address is in the ip header and a segment does not carry
         * it, so it is filled in here before the state machine sees it
         */
        c->remote = from;
    }
    struct seen was = seen_of(c);
    tcp_input(c, &seg, p + seg.payload_at, pit_uptime_ms());
    wake_if_moved(c, was);

    /*
     * and the thread that sends told to look again: a segment in may
     * leave its connection something to answer, and one from this
     * machine's own address comes in during that thread's pass, sending,
     * which may have gone by the connection that has to answer already
     */
    net_wake();
}

/* give every connection its chance to speak. */
static void tcp_run(void)
{
    uint64_t now = pit_uptime_ms();

    for (int i = 0; i < TCP_CONN_MAX; i++) {
        struct tcp_conn *c = &conns[i];
        if (c->state == TCP_CLOSED) {
            continue;
        }
        struct seen was = seen_of(c);
        for (int guard = 0; guard < 16; guard++) {
            size_t n = tcp_tick(c, now, tcp_out, sizeof tcp_out);
            if (n == 0) {
                break;
            }
            if (!net_send_ip(c->remote, IP_PROTO_TCP, tcp_out, n)) {
                /* arp has not answered yet. */
                break;
            }
        }
        wake_if_moved(c, was);
    }
}

int net_tcp_connect(ipv4 to, uint16_t port)
{
    if (!up) {
        return -1;
    }

    /* a finished connection still holding its slot is fair game. */
    uint64_t now = pit_uptime_ms();
    bool any_free = false;
    for (int i = 0; i < TCP_CONN_MAX; i++) {
        if (tcp_finished(&conns[i], now)) {
            any_free = true;
            break;
        }
    }
    if (!any_free) {
        int oldest = -1;
        for (int i = 0; i < TCP_CONN_MAX; i++) {
            if (conns[i].state != TCP_TIME_WAIT) {
                continue;
            }
            if (oldest < 0 || conns[i].closed_ms < conns[oldest].closed_ms) {
                oldest = i;
            }
        }
        if (oldest >= 0) {
            memset(&conns[oldest], 0, sizeof conns[oldest]);
        }
    }

    for (int i = 0; i < TCP_CONN_MAX; i++) {
        if (!tcp_finished(&conns[i], now)) {
            continue;
        }
        /* the initial sequence number has to differ between connections. */
        uint32_t iss = (uint32_t)(pit_uptime_ms() * 2654435761u) + next_port;

        tcp_connect(&conns[i], my_ip, next_port, to, port, iss,
                    pit_uptime_ms());
        next_port++;
        if (next_port < 40000) {
            next_port = 40000;
        }
        return i;
    }
    return -1;
}

int net_tcp_listen(uint16_t port)
{
    if (!up) {
        return -1;
    }
    for (int i = 0; i < TCP_CONN_MAX; i++) {
        if (conns[i].state == TCP_CLOSED) {
            uint32_t iss = (uint32_t)(pit_uptime_ms() * 2654435761u) + port;
            tcp_listen(&conns[i], my_ip, port, iss);
            return i;
        }
    }
    return -1;
}

static struct tcp_conn *owned(int owner, int handle)
{
    int i = handle - TCP_HANDLE_BASE;
    if (i < 0 || i >= TCP_CONN_MAX) {
        return NULL;
    }
    struct tcp_conn *c = &conns[i];
    if (c->state == TCP_CLOSED && c->error == NULL) {
        return NULL;
    }
    return c->owner == owner ? c : NULL;
}

/*
 * a connection given something to send, by its owner: the syn, bytes or
 * the fin. only the stack's thread sends, and it is told to look now
 * rather than at its next frame or its fallback, half a second off
 */
int net_tcp_open(int owner, ipv4 to, uint16_t port)
{
    int i = net_tcp_connect(to, port);
    if (i < 0) {
        return -1;
    }
    conns[i].owner = owner;
    net_wake();
    return TCP_HANDLE_BASE + i;
}

int net_tcp_serve(int owner, uint16_t port)
{
    int i = net_tcp_listen(port);
    if (i < 0) {
        return -1;
    }
    conns[i].owner = owner;
    return TCP_HANDLE_BASE + i;
}

int64_t net_tcp_send(int owner, int handle, const void *data, size_t len)
{
    struct tcp_conn *c = owned(owner, handle);
    if (c == NULL) {
        return -1;
    }
    uint64_t flags = spin_lock_irq(&net_lock);
    size_t n = tcp_write(c, data, len);
    spin_unlock_irq(&net_lock, flags);

    if (n == 0 && c->state != TCP_ESTABLISHED && c->state != TCP_CLOSE_WAIT) {
        return -1;      /* not a full buffer, there is no connection */
    }
    if (n > 0) {
        net_wake();
    }
    return (int64_t)n;
}

int64_t net_tcp_recv(int owner, int handle, void *out, size_t max)
{
    struct tcp_conn *c = owned(owner, handle);
    if (c == NULL) {
        return -1;
    }
    uint64_t flags = spin_lock_irq(&net_lock);
    int64_t n = (int64_t)tcp_read(c, out, max);

    /* nothing to read, and nothing ever will be. */
    enum tcp_state st = c->state;
    if (n == 0 && st != TCP_CLOSE_WAIT && st != TCP_CLOSED
        && st != TCP_LAST_ACK && st != TCP_TIME_WAIT) {
        n = -1;
    }
    spin_unlock_irq(&net_lock, flags);
    return n;
}

bool net_tcp_shut(int owner, int handle)
{
    struct tcp_conn *c = owned(owner, handle);
    if (c == NULL) {
        return false;
    }
    uint64_t flags = spin_lock_irq(&net_lock);
    struct seen was = seen_of(c);
    tcp_close(c);
    wake_if_moved(c, was);
    spin_unlock_irq(&net_lock, flags);
    net_wake();
    return true;
}

bool net_tcp_give(int i_owner, int i_handle, int i_new_owner)
{
    uint64_t u_flags = spin_lock_irq(&net_lock);
    struct tcp_conn *p_conn = owned(i_owner, i_handle);
    if (p_conn != NULL) {
        p_conn->owner = i_new_owner;
    }
    spin_unlock_irq(&net_lock, u_flags);
    return p_conn != NULL;
}

int64_t net_tcp_room(int i_owner, int i_handle)
{
    uint64_t u_flags = spin_lock_irq(&net_lock);
    struct tcp_conn *p_conn = owned(i_owner, i_handle);
    int64_t i_room = (p_conn != NULL) ? (int64_t)tcp_writable(p_conn) : -1;
    spin_unlock_irq(&net_lock, u_flags);
    return i_room;
}

int64_t net_tcp_waiting(int i_owner, int i_handle)
{
    uint64_t u_flags = spin_lock_irq(&net_lock);
    struct tcp_conn *p_conn = owned(i_owner, i_handle);
    int64_t i_waiting = (p_conn != NULL) ? (int64_t)p_conn->recv_len : -1;
    spin_unlock_irq(&net_lock, u_flags);
    return i_waiting;
}

bool net_tcp_ends(int i_owner, int i_handle, ipv4 *p_local,
                  uint16_t *p_local_port, ipv4 *p_remote,
                  uint16_t *p_remote_port)
{
    uint64_t u_flags = spin_lock_irq(&net_lock);
    struct tcp_conn *p_conn = owned(i_owner, i_handle);
    if (p_conn != NULL) {
        *p_local = p_conn->local;
        *p_local_port = p_conn->local_port;
        *p_remote = p_conn->remote;
        *p_remote_port = p_conn->remote_port;
    }
    spin_unlock_irq(&net_lock, u_flags);
    return p_conn != NULL;
}

int net_tcp_error(int i_owner, int i_handle)
{
    uint64_t u_flags = spin_lock_irq(&net_lock);
    struct tcp_conn *p_conn = owned(i_owner, i_handle);
    int i_errno = (p_conn != NULL) ? p_conn->i_errno : 0;
    spin_unlock_irq(&net_lock, u_flags);
    return i_errno;
}

int net_tcp_state(int owner, int handle)
{
    struct tcp_conn *c = owned(owner, handle);
    return c == NULL ? -1 : (int)c->state;
}

ipv4 net_router(void)
{
    return my_router;
}

bool net_send_ip(ipv4 to, uint8_t protocol, const void *payload, size_t len)
{
    if (!up || len + IP_HEADER_MIN > ETHER_MTU) {
        return false;
    }

    /* a datagram addressed to this machine's own address must never reach the wire. */
    if (my_ip != 0 && to == my_ip) {
        /*
         * on the stack rather than static, unlike every other buffer in
         * this file, and for one reason: this path *re-enters itself*.
         * a loopback echo request reaches got_icmp, which answers it,
         * which comes straight back through here, and a shared buffer
         * would have the inner datagram overwrite the outer one while
         * the outer parse still holds pointers into it.
         *
         * the depth is two and cannot be more: an echo reply provokes no
         * further send, and a udp datagram reaching a socket provokes
         * none either. two of these plus got_icmp's own reply buffer is
         * about four and a half kilobytes of a sixteen kilobyte kernel
         * stack, which is worth it to not depend on that
         */
        uint8_t loop[ETHER_MTU];
        size_t at = ip_build(loop, my_ip, to, protocol, (uint16_t)len,
                             (uint16_t)(pit_uptime_ms() & 0xffff));
        memcpy(loop + at, payload, len);

        got_ip(loop, at + len);
        return true;
    }

    /*
     * one for every machine on the wire goes to all of them, with no one
     * to ask where they are, and from whatever address this has, none
     * included: the first a dhcp client sends goes out before it has one
     */
    if (net_is_broadcast(to)) {
        static uint8_t s_arr_all[ETHER_MTU];
        size_t sz_at = ip_build(s_arr_all, my_ip, to, protocol, (uint16_t)len,
                                (uint16_t)(pit_uptime_ms() & 0xffff));
        memcpy(s_arr_all + sz_at, payload, len);
        return send_frame(&MAC_BROADCAST, ETHERTYPE_IPV4, s_arr_all,
                          sz_at + len);
    }

    /* who to hand it to. an address on this wire goes straight to that machine. */
    ipv4 hop = hop_for(to);
    if (hop == 0) {
        return false;
    }

    struct mac to_mac;
    bool known;

    uint64_t flags = spin_lock_irq(&net_lock);
    known = arp_lookup(&cache, hop, pit_uptime_ms(), &to_mac);
    spin_unlock_irq(&net_lock, flags);

    if (!known) {
        /*
         * ask, and say no. a send that blocked here would be a machine
         * that stops when one address does not answer, and the caller
         * trying again in a moment is both simpler and what every stack
         * actually does underneath.
         *
         * the question is about the *next hop*: asking this wire who
         * has 104.20.23.154 gets no answer from anybody, forever
         */
        net_arp_request(hop);
        return false;
    }

    static uint8_t datagram[ETHER_MTU];
    size_t at = ip_build(datagram, my_ip, to, protocol, (uint16_t)len,
                         (uint16_t)(pit_uptime_ms() & 0xffff));
    memcpy(datagram + at, payload, len);

    return send_frame(&to_mac, ETHERTYPE_IPV4, datagram, at + len);
}

/*
 * every one of these takes the interface's lock, because a datagram is
 * delivered on the poll thread and taken on whichever thread the program
 * happens to be. the pure half in socket.c has no idea any of that is
 * happening, which is what let it be tested against a table in memory
 */

static struct socket_table sockets;

/*
 * and the ping sockets, an echo request out and its replies back, in a
 * table of their own, known by the identifier the requests carry the
 * way a datagram is known by its port. their handles are offset, the
 * way a connection's are, so every call below serves both
 */
static struct socket_table pings;

static struct socket_table *table_of(int *p_handle)
{
    if (*p_handle >= PING_HANDLE_BASE) {
        *p_handle -= PING_HANDLE_BASE;
        return &pings;
    }
    return &sockets;
}

int net_ping_open(int i_owner, uint16_t u_id)
{
    uint64_t u_flags = spin_lock_irq(&net_lock);
    int i_handle = socket_open(&pings, i_owner, u_id);
    spin_unlock_irq(&net_lock, u_flags);
    return (i_handle < 0) ? i_handle : PING_HANDLE_BASE + i_handle;
}

int net_socket_open(int owner, uint16_t port)
{
    uint64_t flags = spin_lock_irq(&net_lock);
    int h = socket_open(&sockets, owner, port);
    spin_unlock_irq(&net_lock, flags);
    return h;
}

bool net_socket_close(int owner, int handle)
{
    struct socket_table *p_table = table_of(&handle);
    uint64_t flags = spin_lock_irq(&net_lock);
    bool ok = socket_close(p_table, owner, handle);
    spin_unlock_irq(&net_lock, flags);
    return ok;
}

int64_t net_socket_take(int owner, int handle, ipv4 *from,
                        uint16_t *from_port, void *out, size_t max)
{
    struct socket_table *p_table = table_of(&handle);
    uint64_t flags = spin_lock_irq(&net_lock);
    int64_t n = socket_take(p_table, owner, handle, from, from_port, out, max);
    spin_unlock_irq(&net_lock, flags);
    return n;
}

size_t net_socket_pending(int i_owner, int i_handle)
{
    struct socket_table *p_table = table_of(&i_handle);
    uint64_t u_flags = spin_lock_irq(&net_lock);
    size_t sz_count = socket_waiting(p_table, i_owner, i_handle);
    spin_unlock_irq(&net_lock, u_flags);
    return sz_count;
}

bool net_socket_send(int owner, int handle, ipv4 to, uint16_t port,
                     const void *data, size_t len)
{
    uint16_t mine;
    bool b_ping = handle >= PING_HANDLE_BASE;
    struct socket_table *p_table = table_of(&handle);

    uint64_t flags = spin_lock_irq(&net_lock);
    bool ok = socket_port(p_table, owner, handle, &mine);
    spin_unlock_irq(&net_lock, flags);

    if (!ok || len + UDP_HEADER_LEN + IP_HEADER_MIN > ETHER_MTU) {
        return false;
    }

    /* built outside the lock. */
    static uint8_t datagram[ETHER_MTU];
    if (b_ping) {
        /*
         * the caller's echo request, with this socket's identifier in it
         * whatever the caller put there, and the checksum made over what
         * is actually sent
         */
        struct icmp_echo e;
        if (!icmp_parse_request(data, len, &e)) {
            return false;
        }
        size_t n = icmp_build_echo(datagram, ICMP_ECHO_REQUEST, mine, e.seq,
                                   (const uint8_t *)data + e.payload_at,
                                   e.payload_len);
        return net_send_ip(to, IP_PROTO_ICMP, datagram, n);
    }
    size_t n = udp_build(datagram, my_ip, to, mine, port, data, len);

    return net_send_ip(to, IP_PROTO_UDP, datagram, n);
}


static void got_arp(const uint8_t *p, size_t len)
{
    struct arp_packet a;
    if (!arp_parse(p, len, &a)) {
        return;
    }

    /* learn from anything that speaks, request or reply. */
    uint64_t flags = spin_lock_irq(&net_lock);
    arp_learn(&cache, a.sender_ip, &a.sender_mac, pit_uptime_ms());
    spin_unlock_irq(&net_lock, flags);
    waitq_wake_all(&s_stack_queue);

    if (a.op == ARP_REQUEST && my_ip != 0 && a.target_ip == my_ip) {
        uint8_t reply[ARP_PACKET_LEN];
        arp_build(reply, ARP_REPLY, e1000_mac(), my_ip,
                  &a.sender_mac, a.sender_ip);
        send_frame(&a.sender_mac, ETHERTYPE_ARP, reply, sizeof reply);
    }
}

static void got_icmp(const struct ip_header *ih, const uint8_t *p, size_t len)
{
    struct icmp_echo e;
    if (!icmp_parse_echo(p, len, &e)) {
        return;
    }

    /*
     * a request is answered, with the payload copied straight back. a
     * reply is the answer to a ping socket's request, whole, header and
     * all, to whichever one sent it, by the identifier it carries
     */
    if (e.type == ICMP_ECHO_REPLY) {
        uint64_t u_flags = spin_lock_irq(&net_lock);
        int i_to = socket_deliver(&pings, e.id, ih->from, 0, p, len);
        spin_unlock_irq(&net_lock, u_flags);
        if (i_to >= 0) {
            waitq_wake_all(&s_arr_ping_queues[i_to]);
        }
        return;
    }
    if (e.type != ICMP_ECHO_REQUEST) {
        return;
    }
    uint8_t reply[ETHER_MTU];
    if (ICMP_HEADER_LEN + e.payload_len > sizeof reply) {
        return;
    }
    size_t n = icmp_build_echo(reply, ICMP_ECHO_REPLY, e.id, e.seq,
                               p + e.payload_at, e.payload_len);
    net_send_ip(ih->from, IP_PROTO_ICMP, reply, n);
}

static void got_ip(const uint8_t *p, size_t len)
{
    struct ip_header ih;
    if (!ip_parse(p, len, &ih)) {
        return;
    }

    /*
     * not for this machine. one with no address yet takes what is sent
     * to it, since a server answers a dhcp client at the address it is
     * offering, before the client has said it will take it
     */
    if (my_ip != 0 && ih.to != my_ip && !net_is_broadcast(ih.to)) {
        return;
    }

    const uint8_t *payload = p + ih.payload_at;
    size_t payload_len = ih.payload_len;

    if (ih.protocol == IP_PROTO_TCP) {
        /*
         * FIXME: this runs on the poll thread holding no lock, and
         * tcp_input rewrites the connection it lands on: state, sequence
         * numbers, and the receive buffer that an application may be
         * reading under net_lock at that same moment. tcp_run() below is
         * the same, ticking and sending out of the same structs. every
         * socket entry point in this file takes that lock, so the
         * lock exists and the half of the stack sharing these connections
         * is the half that does not hold it. one tcp_read copying down
         * through recv_buf while take_payload copies into it is the whole
         * failure: a stream comes back with bytes repeated or skipped.
         */
        got_tcp(ih.from, ih.to, payload, payload_len);
    } else if (ih.protocol == IP_PROTO_ICMP) {
        got_icmp(&ih, payload, payload_len);
    } else if (ih.protocol == IP_PROTO_UDP) {
        struct udp_header uh;
        if (!udp_parse(payload, payload_len, ih.from, ih.to, &uh)) {
            return;
        }
        /* and now there is somewhere for it to go. */
        uint64_t flags = spin_lock_irq(&net_lock);
        int i_to = socket_deliver(&sockets, uh.to_port, ih.from,
                                  uh.from_port, payload + uh.payload_at,
                                  uh.payload_len);
        spin_unlock_irq(&net_lock, flags);
        if (i_to >= 0) {
            waitq_wake_all(&s_arr_socket_queues[i_to]);
        }
    }
}

void net_receive(const uint8_t *frame, size_t len)
{
    /* an interface that is down hears nothing */
    if (!up) {
        return;
    }
    struct ether_header eh;
    if (!ether_parse(frame, len, &eh)) {
        return;
    }

    const uint8_t *payload = frame + ETHER_HEADER_LEN;
    size_t payload_len = len - ETHER_HEADER_LEN;

    if (eh.type == ETHERTYPE_ARP) {
        got_arp(payload, payload_len);
    } else if (eh.type == ETHERTYPE_IPV4) {
        got_ip(payload, payload_len);
    }
    /*
     * and everything else on the wire is somebody else's protocol,
     * which is most of what arrives and is not an error
     */
}

/* which thread drains the card, so the interrupt has somebody to wake */
static int poll_tid = -1;

/*
 * called from the card's interrupt handler, and therefore allowed to do
 * almost nothing, and by whatever leaves a connection something to send
 */
static void net_wake(void)
{
    if (poll_tid >= 0) {
        sched_wake_thread(poll_tid);
    }
}

void net_service_ready(void)
{
    struct thread *me = sched_current();
    poll_tid = (me != NULL) ? me->id : -1;
    e1000_on_arrival(net_wake);
}

void net_poll(void)
{
    for (;;) {
        size_t n = e1000_receive(in_frame, sizeof in_frame);
        if (n == 0) {
            break;
        }
        net_receive(in_frame, n);
    }

    /*
     * after the frames rather than before: an acknowledgement that just
     * arrived should stop a retransmission now, not in half a second
     */
    tcp_run();
}
