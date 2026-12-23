// SPDX-License-Identifier: GPL-2.0-only
/*
 * fs/signalfd.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * signalfd: the signals of a set, taken by reading a file rather than by
 * a handler, whoever reads it taking its own.
 */

#include <velvet/syscalls.h>
#include <velvet/errno.h>
#include <velvet/file.h>
#include <velvet/kmalloc.h>
#include <velvet/poll.h>
#include <velvet/process.h>
#include <velvet/sched.h>
#include <velvet/signal.h>
#include <velvet/string.h>
#include <velvet/thread.h>
#include <asm/uaccess.h>
#include <uapi/velvet/poll.h>
#include <uapi/velvet/signalfd.h>

_Static_assert(sizeof(struct signalfd_siginfo) == 128,
               "a signal is 128 bytes as a read hands it over");

/*
 * the set, which signalfd4 on the descriptor changes while it may be
 * read: one word, read and written whole
 */
struct signalfd {
    uint64_t u_mask;
};

static void tell(struct signalfd_siginfo *p_out, int i_sig,
                 const struct signal_origin *p_origin)
{
    memset(p_out, 0, sizeof *p_out);
    p_out->ssi_signo = (uint32_t)i_sig;
    p_out->ssi_code = p_origin->i_code;
    p_out->ssi_pid = (uint32_t)p_origin->i_pid;
    p_out->ssi_uid = p_origin->u_uid;
    p_out->ssi_status = p_origin->i_status;
    p_out->ssi_addr = p_origin->u_addr;
}

/*
 * as many of the set's signals pending for the reader, its own or its
 * process's, as fit, lowest first, waiting while there are none. the
 * queue is every signal raised at the process, blocked or not, which is
 * what the set's usually are
 */
static int64_t signalfd_read(struct file *p_file, void *p_buf, size_t sz_len)
{
    const struct signalfd *p_sfd = p_file->p_private;
    struct signalfd_siginfo *p_out = p_buf;
    size_t sz_room = sz_len / sizeof *p_out;
    bool b_block = (p_file->u_flags & O_NONBLOCK) == 0;
    int i_tid = current_tid();
    struct waitq *q = process_raised(current_pid());
    size_t sz_got = 0;
    int64_t i_result = 0;

    if (sz_room == 0) {
        return -EINVAL;
    }
    while (i_result == 0) {
        if (b_block && q != NULL) {
            waitq_enqueue(q);
        }
        uint64_t u_mask = __atomic_load_n(&p_sfd->u_mask, __ATOMIC_RELAXED);
        struct signal_origin origin;
        int i_sig;
        while (sz_got < sz_room
               && (i_sig = process_take_from(i_tid, u_mask, &origin)) != 0) {
            tell(&p_out[sz_got++], i_sig, &origin);
        }
        i_result = (sz_got > 0) ? (int64_t)(sz_got * sizeof *p_out)
                 : !b_block ? -EAGAIN
                 : process_interrupt_pending(i_tid) ? -EINTR
                 : 0;
        if (i_result == 0) {
            waitq_sleep();
        } else if (b_block && q != NULL) {
            wait_end();
        }
    }
    return i_result;
}

static uint32_t signalfd_poll(struct file *p_file, struct poll_table *p_table)
{
    const struct signalfd *p_sfd = p_file->p_private;
    struct waitq *q = process_raised(current_pid());
    if (q != NULL) {
        poll_wait(p_file, q, p_table);
    }
    uint64_t u_mask = __atomic_load_n(&p_sfd->u_mask, __ATOMIC_RELAXED);
    return (process_pending(current_tid()) & u_mask) ? POLLIN : 0;
}

static void signalfd_release(struct file *p_file)
{
    kfree(p_file->p_private);
}

static const struct file_operations s_signalfd_ops = {
    .read = signalfd_read,
    .poll = signalfd_poll,
    .release = signalfd_release,
};

/*
 * a new signalfd on the set at u_mask for i_fd -1, or the set of the
 * one at i_fd changed, its flags as they were. SIGKILL and SIGSTOP are
 * never taken this way, and are left out of any set
 */
int64_t sys_signalfd4(int i_fd, uint64_t u_mask, uint64_t u_size, int i_flags)
{
    uint64_t u_set;
    if ((i_flags & ~(SFD_CLOEXEC | SFD_NONBLOCK)) != 0
        || u_size != SIGSET_BYTES) {
        return -EINVAL;
    }
    if (get_user_u64(&u_set, u_mask) != 0) {
        return -EFAULT;
    }
    u_set &= ~(SIGNAL_BIT(SIGKILL) | SIGNAL_BIT(SIGSTOP));

    if (i_fd != -1) {
        struct file *p_file = process_fd_file(current_pid(), i_fd);
        if (p_file == NULL) {
            return -EBADF;
        }
        int64_t i_result = -EINVAL;
        if (p_file->p_ops == &s_signalfd_ops) {
            struct signalfd *p_sfd = p_file->p_private;
            __atomic_store_n(&p_sfd->u_mask, u_set, __ATOMIC_RELAXED);
            i_result = i_fd;
        }
        file_put(p_file);
        /* a poll waiting on the old set looks at the new one */
        struct waitq *q = process_raised(current_pid());
        if (i_result >= 0 && q != NULL) {
            waitq_wake_all(q);
        }
        return i_result;
    }

    struct signalfd *p_sfd = kmalloc(sizeof *p_sfd);
    if (p_sfd == NULL) {
        return -ENOMEM;
    }
    p_sfd->u_mask = u_set;
    struct file *p_file = anon_file(&s_signalfd_ops, "signalfd", p_sfd,
                                    i_flags);
    if (p_file == NULL) {
        kfree(p_sfd);
        return -ENOMEM;
    }
    return install_fd(p_file, (i_flags & SFD_CLOEXEC) != 0);
}

int64_t sys_signalfd(int i_fd, uint64_t u_mask, uint64_t u_size)
{
    return sys_signalfd4(i_fd, u_mask, u_size, 0);
}
