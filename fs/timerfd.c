// SPDX-License-Identifier: GPL-2.0-only
/*
 * fs/timerfd.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * timerfd: a timer on the kernel's list, read as how many times it has
 * gone off since the last read.
 */

#include <velvet/syscalls.h>
#include <velvet/errno.h>
#include <velvet/epoch.h>
#include <velvet/file.h>
#include <velvet/kmalloc.h>
#include <velvet/pit.h>
#include <velvet/poll.h>
#include <velvet/process.h>
#include <velvet/sched.h>
#include <velvet/spinlock.h>
#include <velvet/string.h>
#include <velvet/thread.h>
#include <velvet/timer.h>
#include <asm/uaccess.h>
#include <uapi/velvet/poll.h>
#include <uapi/velvet/time.h>
#include <uapi/velvet/timerfd.h>

/* as far off as a time may be set, which no sum with the clock overflows */
#define FAR_MS (UINT64_MAX / 4)

struct timerfd {
    /*
     * the setting, held while the timer is set or stopped. the timer's
     * expiry runs under the list's lock and takes nothing of this one:
     * it says it went off, and wakes whoever reads
     */
    struct spinlock lock;
    struct ktimer timer;
    struct waitq readable;
    bool b_fired;               /* gone off, not yet counted, the tick's */
    bool b_armed;
    uint64_t u_due;             /* the next time it goes off, while armed */
    uint64_t u_every;           /* how often after that, 0 for once */
    uint64_t u_ticks;           /* the times it went off no read has taken */
    int i_clock;
};

static void rings(void *p_arg)
{
    struct timerfd *p_t = p_arg;
    __atomic_store_n(&p_t->b_fired, true, __ATOMIC_RELEASE);
    waitq_wake_all(&p_t->readable);
}

/*
 * the times it has gone off by u_now counted, and one that repeats set
 * again on its beat, which is how a timer repeats when the tick that
 * runs it may set none. a time that has passed counts whether or not the
 * tick has come to it yet, so a reading is never a tick late
 */
static void settle(struct timerfd *p_t, uint64_t u_now)
{
    bool b_fired = __atomic_exchange_n(&p_t->b_fired, false,
                                       __ATOMIC_ACQ_REL);
    if (!p_t->b_armed || (!b_fired && p_t->u_due > u_now)) {
        return;
    }
    timer_stop(&p_t->timer);
    /* gone off between the look and the stop: it is counted here */
    __atomic_store_n(&p_t->b_fired, false, __ATOMIC_RELAXED);
    if (p_t->u_every == 0) {
        p_t->u_ticks++;
        p_t->b_armed = false;
        return;
    }
    u_now = (u_now > p_t->u_due) ? u_now : p_t->u_due;
    p_t->u_ticks += timer_forward(&p_t->u_due, p_t->u_every, u_now);
    timer_set(&p_t->timer, p_t->u_due);
}

/* a time as ms, rounded up so a timer never goes off early: false for none */
static bool ms_of(const struct timespec *p_ts, uint64_t *p_ms)
{
    if (p_ts->tv_sec < 0 || p_ts->tv_nsec < 0
        || p_ts->tv_nsec >= 1000000000) {
        return false;
    }
    uint64_t u_sec = (uint64_t)p_ts->tv_sec;
    *p_ms = (u_sec >= FAR_MS / 1000)
            ? FAR_MS
            : u_sec * 1000 + ((uint64_t)p_ts->tv_nsec + 999999) / 1000000;
    return true;
}

static struct timespec ts_of(uint64_t u_ms)
{
    return (struct timespec){ .tv_sec = (int64_t)(u_ms / 1000),
                              .tv_nsec = (int64_t)(u_ms % 1000) * 1000000 };
}

/*
 * what it is set to as timerfd_gettime says it: how long until it next
 * goes off, never 0 while it is armed, and how often after that
 */
static struct itimerspec reading(struct timerfd *p_t, uint64_t u_now)
{
    struct itimerspec its;
    memset(&its, 0, sizeof its);
    settle(p_t, u_now);
    if (p_t->b_armed) {
        its.it_value = ts_of((p_t->u_due > u_now) ? p_t->u_due - u_now : 1);
        its.it_interval = ts_of(p_t->u_every);
    }
    return its;
}

/*
 * when a time it was set to comes, by the timer list's clock, ms since
 * boot: from now, or a reading of its own clock. the wall clock's is
 * turned into one from now as it is set, so setting the wall clock later
 * does not move it
 */
static uint64_t due_of(const struct timerfd *p_t, bool b_absolute,
                       uint64_t u_ms, uint64_t u_now)
{
    if (!b_absolute) {
        return u_now + u_ms;
    }
    if (p_t->i_clock == CLOCK_REALTIME
        || p_t->i_clock == CLOCK_REALTIME_ALARM) {
        uint64_t u_wall = epoch_now_ms();
        return (u_ms > u_wall) ? u_now + (u_ms - u_wall) : u_now;
    }
    return u_ms;
}

static int64_t timerfd_read(struct file *p_file, void *p_buf, size_t sz_len)
{
    struct timerfd *p_t = p_file->p_private;
    bool b_block = (p_file->u_flags & O_NONBLOCK) == 0;
    uint64_t u_ticks = 0;
    int64_t i_result = 0;

    if (sz_len < sizeof u_ticks) {
        return -EINVAL;
    }
    while (i_result == 0) {
        /* queued before the look, since the tick says it went off unlocked */
        if (b_block) {
            waitq_enqueue(&p_t->readable);
        }
        uint64_t u_flags = spin_lock_irq(&p_t->lock);
        settle(p_t, pit_uptime_ms());
        u_ticks = p_t->u_ticks;
        p_t->u_ticks = 0;
        spin_unlock_irq(&p_t->lock, u_flags);
        i_result = (u_ticks > 0) ? (int64_t)sizeof u_ticks
                 : !b_block ? -EAGAIN
                 : process_interrupt_pending(current_tid()) ? -EINTR
                 : 0;
        if (i_result == 0) {
            waitq_sleep();
        } else if (b_block) {
            wait_end();
        }
    }
    if (i_result > 0) {
        memcpy(p_buf, &u_ticks, sizeof u_ticks);
    }
    return i_result;
}

static uint32_t timerfd_poll(struct file *p_file, struct poll_table *p_table)
{
    struct timerfd *p_t = p_file->p_private;
    poll_wait(p_file, &p_t->readable, p_table);
    uint64_t u_flags = spin_lock_irq(&p_t->lock);
    settle(p_t, pit_uptime_ms());
    bool b_ready = p_t->u_ticks > 0;
    spin_unlock_irq(&p_t->lock, u_flags);
    return b_ready ? POLLIN : 0;
}

/* stopped first: an expiry still running is done by then */
static void timerfd_release(struct file *p_file)
{
    struct timerfd *p_t = p_file->p_private;
    timer_stop(&p_t->timer);
    kfree(p_t);
}

static const struct file_operations s_timerfd_ops = {
    .read = timerfd_read,
    .poll = timerfd_poll,
    .release = timerfd_release,
};

int64_t sys_timerfd_create(int i_clock, int i_flags)
{
    if ((i_flags & ~(TFD_CLOEXEC | TFD_NONBLOCK)) != 0) {
        return -EINVAL;
    }
    switch (i_clock) {
    case CLOCK_REALTIME:
    case CLOCK_MONOTONIC:
    case CLOCK_BOOTTIME:
        break;
    case CLOCK_REALTIME_ALARM:
    case CLOCK_BOOTTIME_ALARM:
        if (process_uid(current_pid()) != 0) {
            return -EPERM;
        }
        break;
    default:
        return -EINVAL;
    }
    struct timerfd *p_t = kmalloc(sizeof *p_t);
    if (p_t == NULL) {
        return -ENOMEM;
    }
    memset(p_t, 0, sizeof *p_t);
    spin_init_unlisted(&p_t->lock, "timerfd", LOCK_RANK_TIMERFD);
    p_t->timer.expire = rings;
    p_t->timer.p_arg = p_t;
    p_t->i_clock = i_clock;
    struct file *p_file = anon_file(&s_timerfd_ops, "timerfd", p_t, i_flags);
    if (p_file == NULL) {
        kfree(p_t);
        return -ENOMEM;
    }
    return install_fd(p_file, (i_flags & TFD_CLOEXEC) != 0);
}

/* the timerfd at descriptor i_fd, with a reference to put: or NULL, why */
static struct file *timerfd_at(int i_fd, int64_t *p_why)
{
    struct file *p_file = process_fd_file(current_pid(), i_fd);
    *p_why = (p_file == NULL) ? -EBADF : 0;
    if (p_file != NULL && p_file->p_ops != &s_timerfd_ops) {
        file_put(p_file);
        p_file = NULL;
        *p_why = -EINVAL;
    }
    return p_file;
}

/*
 * TFD_TIMER_CANCEL_ON_SET is refused: nothing tells a timer the wall
 * clock was set, so one could not be told to give up when it is
 */
int64_t sys_timerfd_settime(int i_fd, int i_flags, uint64_t u_new,
                            uint64_t u_old)
{
    struct itimerspec next;
    uint64_t u_value;
    uint64_t u_every;
    int64_t i_why;

    if ((i_flags & ~TFD_TIMER_ABSTIME) != 0) {
        return -EINVAL;
    }
    if (copy_from_user(&next, u_new, sizeof next) != 0) {
        return -EFAULT;
    }
    if (!ms_of(&next.it_value, &u_value) || !ms_of(&next.it_interval,
                                                   &u_every)) {
        return -EINVAL;
    }
    struct file *p_file = timerfd_at(i_fd, &i_why);
    if (p_file == NULL) {
        return i_why;
    }
    struct timerfd *p_t = p_file->p_private;
    uint64_t u_now = pit_uptime_ms();
    uint64_t u_flags = spin_lock_irq(&p_t->lock);
    struct itimerspec was = reading(p_t, u_now);
    timer_stop(&p_t->timer);
    __atomic_store_n(&p_t->b_fired, false, __ATOMIC_RELAXED);
    p_t->u_ticks = 0;
    p_t->b_armed = u_value != 0;
    p_t->u_every = u_every;
    if (p_t->b_armed) {
        p_t->u_due = due_of(p_t, (i_flags & TFD_TIMER_ABSTIME) != 0, u_value,
                            u_now);
        timer_set(&p_t->timer, p_t->u_due);
    }
    spin_unlock_irq(&p_t->lock, u_flags);
    file_put(p_file);
    if (u_old != 0 && copy_to_user(u_old, &was, sizeof was) != 0) {
        return -EFAULT;
    }
    return 0;
}

int64_t sys_timerfd_gettime(int i_fd, uint64_t u_now_set)
{
    int64_t i_why;
    struct file *p_file = timerfd_at(i_fd, &i_why);
    if (p_file == NULL) {
        return i_why;
    }
    struct timerfd *p_t = p_file->p_private;
    uint64_t u_flags = spin_lock_irq(&p_t->lock);
    struct itimerspec its = reading(p_t, pit_uptime_ms());
    spin_unlock_irq(&p_t->lock, u_flags);
    file_put(p_file);
    return (copy_to_user(u_now_set, &its, sizeof its) == 0) ? 0 : -EFAULT;
}
