// SPDX-License-Identifier: GPL-2.0-only
/*
 * fs/eventfd.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * eventfd: a counter one side adds to by writing and the other takes by
 * reading, waiting while there is nothing to take or no room to add.
 */

#include <velvet/syscalls.h>
#include <velvet/errno.h>
#include <velvet/file.h>
#include <velvet/kmalloc.h>
#include <velvet/poll.h>
#include <velvet/process.h>
#include <velvet/sched.h>
#include <velvet/spinlock.h>
#include <velvet/string.h>
#include <velvet/thread.h>
#include <uapi/velvet/eventfd.h>
#include <uapi/velvet/poll.h>

/* the most the count holds: one less than a write may never add */
#define COUNT_MAX (UINT64_MAX - 1)

struct eventfd {
    struct spinlock lock;
    uint64_t u_count;
    bool b_semaphore;           /* a read takes one rather than all */
    struct waitq readable;      /* waiting for the count to be above 0 */
    struct waitq writable;      /* and for room to add to it */
};

/*
 * until b_ready says the count may be taken or added to, the lock held
 * from the look to the change: 0, or -EAGAIN or -EINTR with it let go of
 */
static int64_t wait_for(struct eventfd *p_ev, const struct file *p_file,
                        struct waitq *q, bool (*b_ready)(uint64_t, uint64_t),
                        uint64_t u_arg, uint64_t *p_flags)
{
    *p_flags = spin_lock_irq(&p_ev->lock);
    while (!b_ready(p_ev->u_count, u_arg)) {
        if (p_file->u_flags & O_NONBLOCK) {
            spin_unlock_irq(&p_ev->lock, *p_flags);
            return -EAGAIN;
        }
        /* queued before the look for a signal, as a pipe's wait is */
        waitq_enqueue(q);
        if (process_interrupt_pending(current_tid())) {
            spin_unlock_irq(&p_ev->lock, *p_flags);
            wait_end();
            return -EINTR;
        }
        spin_unlock_irq(&p_ev->lock, *p_flags);
        waitq_sleep();
        *p_flags = spin_lock_irq(&p_ev->lock);
    }
    return 0;
}

static bool any(uint64_t u_count, uint64_t u_unused)
{
    (void)u_unused;
    return u_count > 0;
}

static bool room_for(uint64_t u_count, uint64_t u_add)
{
    return COUNT_MAX - u_count >= u_add;
}

static int64_t eventfd_read(struct file *p_file, void *p_buf, size_t sz_len)
{
    struct eventfd *p_ev = p_file->p_private;
    uint64_t u_flags;
    if (sz_len < sizeof(uint64_t)) {
        return -EINVAL;
    }
    int64_t i_why = wait_for(p_ev, p_file, &p_ev->readable, any, 0,
                             &u_flags);
    if (i_why < 0) {
        return i_why;
    }
    uint64_t u_got = p_ev->b_semaphore ? 1 : p_ev->u_count;
    p_ev->u_count -= u_got;
    waitq_wake_all(&p_ev->writable);
    spin_unlock_irq(&p_ev->lock, u_flags);
    memcpy(p_buf, &u_got, sizeof u_got);
    return sizeof u_got;
}

static int64_t eventfd_write(struct file *p_file, const void *p_buf,
                             size_t sz_len)
{
    struct eventfd *p_ev = p_file->p_private;
    uint64_t u_add;
    uint64_t u_flags;
    if (sz_len < sizeof u_add) {
        return -EINVAL;
    }
    memcpy(&u_add, p_buf, sizeof u_add);
    if (u_add == UINT64_MAX) {
        return -EINVAL;
    }
    int64_t i_why = wait_for(p_ev, p_file, &p_ev->writable, room_for, u_add,
                             &u_flags);
    if (i_why < 0) {
        return i_why;
    }
    p_ev->u_count += u_add;
    waitq_wake_all(&p_ev->readable);
    spin_unlock_irq(&p_ev->lock, u_flags);
    return sizeof u_add;
}

static uint32_t eventfd_poll(struct file *p_file, struct poll_table *p_table)
{
    struct eventfd *p_ev = p_file->p_private;
    poll_wait(p_file, &p_ev->readable, p_table);
    poll_wait(p_file, &p_ev->writable, p_table);
    uint64_t u_flags = spin_lock_irq(&p_ev->lock);
    uint64_t u_count = p_ev->u_count;
    spin_unlock_irq(&p_ev->lock, u_flags);
    return (u_count > 0 ? POLLIN : 0) | (u_count < COUNT_MAX ? POLLOUT : 0);
}

/* nobody waits on it: every waiter holds the file */
static void eventfd_release(struct file *p_file)
{
    kfree(p_file->p_private);
}

static const struct file_operations s_eventfd_ops = {
    .read = eventfd_read,
    .write = eventfd_write,
    .poll = eventfd_poll,
    .release = eventfd_release,
};

int64_t sys_eventfd2(uint32_t u_count, int i_flags)
{
    if ((i_flags & ~(EFD_SEMAPHORE | EFD_CLOEXEC | EFD_NONBLOCK)) != 0) {
        return -EINVAL;
    }
    struct eventfd *p_ev = kmalloc(sizeof *p_ev);
    if (p_ev == NULL) {
        return -ENOMEM;
    }
    memset(p_ev, 0, sizeof *p_ev);
    spin_init_unlisted(&p_ev->lock, "eventfd", LOCK_RANK_EVENTFD);
    p_ev->u_count = u_count;
    p_ev->b_semaphore = (i_flags & EFD_SEMAPHORE) != 0;
    struct file *p_file = anon_file(&s_eventfd_ops, "eventfd", p_ev, i_flags);
    if (p_file == NULL) {
        kfree(p_ev);
        return -ENOMEM;
    }
    return install_fd(p_file, (i_flags & EFD_CLOEXEC) != 0);
}

int64_t sys_eventfd(uint32_t u_count)
{
    return sys_eventfd2(u_count, 0);
}
