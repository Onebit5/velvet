// SPDX-License-Identifier: GPL-2.0-only
/*
 * sched/sigcall.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * signals as a program asks for them: sent, caught, blocked, waited for.
 */

#include <velvet/syscalls.h>
#include <velvet/errno.h>
#include <velvet/process.h>
#include <velvet/sched.h>
#include <velvet/signal.h>
#include <velvet/pit.h>
#include <velvet/string.h>
#include <asm/uaccess.h>
#include <uapi/velvet/signal.h>
#include <uapi/velvet/time.h>

int64_t sys_rt_sigaction(int i_sig, uint64_t u_act, uint64_t u_old,
                         uint64_t u_setsize)
{
    struct sigaction act;
    struct sigaction old;
    if (u_setsize != SIGSET_BYTES || i_sig <= 0 || i_sig >= SIGNAL_MAX) {
        return -EINVAL;
    }
    if (u_act != 0 && copy_from_user(&act, u_act, sizeof act) != 0) {
        return -EFAULT;
    }
    int64_t i_result = process_set_action(current_pid(), i_sig,
                                          (u_act != 0) ? &act : NULL, &old);
    if (i_result == 0 && u_old != 0
        && copy_to_user(u_old, &old, sizeof old) != 0) {
        i_result = -EFAULT;
    }
    return i_result;
}

int64_t sys_rt_sigprocmask(int i_how, uint64_t u_set, uint64_t u_old,
                           uint64_t u_setsize)
{
    uint64_t u_new = 0;
    if (u_setsize != SIGSET_BYTES) {
        return -EINVAL;
    }
    if (u_set != 0) {
        if (i_how != SIG_BLOCK && i_how != SIG_UNBLOCK
            && i_how != SIG_SETMASK) {
            return -EINVAL;
        }
        if (get_user_u64(&u_new, u_set) != 0) {
            return -EFAULT;
        }
    }
    uint64_t u_flags;
    struct task *t = process_lock_task(current_tid(), &u_flags);
    uint64_t u_was = (t != NULL) ? signal_get_mask(&t->sig) : 0;
    process_unlock_slot(u_flags);
    if (t != NULL && u_set != 0) {
        uint64_t u_mask = (i_how == SIG_BLOCK) ? (u_was | u_new)
                        : (i_how == SIG_UNBLOCK) ? (u_was & ~u_new)
                        : u_new;
        process_set_mask(current_tid(), u_mask, false);
    }
    if (u_old != 0 && put_user_u64(u_old, u_was) != 0) {
        return -EFAULT;
    }
    return 0;
}

/* those raised while blocked, which are all that can still be pending */
int64_t sys_rt_sigpending(uint64_t u_set, uint64_t u_setsize)
{
    if (u_setsize != SIGSET_BYTES) {
        return -EINVAL;
    }
    uint64_t u_pending = process_pending(current_tid());
    return (put_user_u64(u_set, u_pending) == 0) ? 0 : -EFAULT;
}

/*
 * sleep until a signal is there to be delivered, which is all that ends
 * the wait: begun before each look, so one raised after the look wakes it
 */
static void wait_for_signal(void)
{
    int i_me = current_tid();
    bool b_wait;
    do {
        wait_begin();
        b_wait = !process_interrupt_pending(i_me);
        if (b_wait) {
            wait_sleep();
        }
        wait_end();
    } while (b_wait);
}

/*
 * under the caller's mask until a handler runs. the mask it replaced is
 * what that handler returns to, which is why the signal state keeps it
 * rather than this call putting it back
 */
int64_t sys_rt_sigsuspend(uint64_t u_set, uint64_t u_setsize)
{
    uint64_t u_mask;
    if (u_setsize != SIGSET_BYTES) {
        return -EINVAL;
    }
    if (get_user_u64(&u_mask, u_set) != 0) {
        return -EFAULT;
    }
    process_set_mask(current_tid(), u_mask, true);
    wait_for_signal();
    return -ERESTARTNOHAND;
}

int64_t sys_pause(void)
{
    wait_for_signal();
    return -ERESTARTNOHAND;
}

/*
 * one of the set, taken without a handler running for it: its number,
 * with what sent it, -EAGAIN when the time is up first, or -EINTR when a
 * signal outside the set came instead. the set is let through the mask
 * for the wait, since a blocked signal would never end one
 */
int64_t sys_rt_sigtimedwait(uint64_t u_set, uint64_t u_info,
                            uint64_t u_timeout, uint64_t u_setsize)
{
    uint64_t u_want;
    struct timespec ts;
    if (u_setsize != SIGSET_BYTES) {
        return -EINVAL;
    }
    if (get_user_u64(&u_want, u_set) != 0) {
        return -EFAULT;
    }
    u_want &= ~(SIGNAL_BIT(SIGKILL) | SIGNAL_BIT(SIGSTOP));
    uint64_t u_deadline = UINT64_MAX;
    if (u_timeout != 0) {
        if (copy_from_user(&ts, u_timeout, sizeof ts) != 0) {
            return -EFAULT;
        }
        if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) {
            return -EINVAL;
        }
        u_deadline = pit_uptime_ms() + (uint64_t)ts.tv_sec * 1000
                     + ((uint64_t)ts.tv_nsec + 999999) / 1000000;
    }

    int i_me = current_tid();
    uint64_t u_flags;
    const struct task *t = process_lock_task(i_me, &u_flags);
    uint64_t u_was = (t != NULL) ? signal_get_mask(&t->sig) : 0;
    process_unlock_slot(u_flags);
    process_set_mask(i_me, u_was & ~u_want, false);

    /*
     * one of the set raised with the set let through is a signal pending
     * like any other, and wakes the wait as any does
     */
    struct signal_origin origin;
    int64_t i_result;
    do {
        wait_begin();
        uint64_t u_now = pit_uptime_ms();
        int i_sig = process_take_from(i_me, u_want, &origin);
        i_result = (i_sig != 0) ? i_sig
                 : (u_now >= u_deadline) ? -EAGAIN
                 : process_interrupt_pending(i_me) ? -EINTR
                 : 0;
        if (i_result == 0) {
            if (u_deadline != UINT64_MAX) {
                wait_timeout(u_deadline - u_now);
            }
            wait_sleep();
        }
        wait_end();
    } while (i_result == 0);

    process_set_mask(i_me, u_was, false);

    if (i_result > 0 && u_info != 0) {
        struct siginfo info;
        signal_info((int)i_result, &origin, &info);
        if (copy_to_user(u_info, &info, sizeof info) != 0) {
            return -EFAULT;
        }
    }
    return i_result;
}

/*
 * the alternate stack. one being run on cannot be changed or turned off,
 * and u_sp, where the caller's stack is, says whether it is
 */
int64_t sys_sigaltstack(uint64_t u_new, uint64_t u_old, uint64_t u_sp)
{
    stack_t next;
    if (u_new != 0 && copy_from_user(&next, u_new, sizeof next) != 0) {
        return -EFAULT;
    }
    uint64_t u_flags;
    struct task *p = process_lock_task(current_tid(), &u_flags);
    stack_t was = { 0, SS_DISABLE, 0, 0 };
    int64_t i_result = 0;
    if (p != NULL) {
        was = p->sig.altstack;
        bool b_on = !(was.ss_flags & SS_DISABLE) && u_sp > was.ss_sp
                    && u_sp <= was.ss_sp + was.ss_size;
        was.ss_flags = b_on ? SS_ONSTACK
                            : (was.ss_flags & SS_DISABLE) ? SS_DISABLE : 0;
        if (u_new != 0) {
            if (b_on) {
                i_result = -EPERM;
            } else if (next.ss_flags & ~(SS_DISABLE | SS_ONSTACK)) {
                i_result = -EINVAL;
            } else if (next.ss_flags & SS_DISABLE) {
                p->sig.altstack.ss_sp = 0;
                p->sig.altstack.ss_size = 0;
                p->sig.altstack.ss_flags = SS_DISABLE;
            } else if (next.ss_size < MINSIGSTKSZ) {
                i_result = -ENOMEM;
            } else {
                p->sig.altstack = next;
                p->sig.altstack.ss_flags = 0;
            }
        }
    }
    process_unlock_slot(u_flags);
    if (i_result == 0 && u_old != 0
        && copy_to_user(u_old, &was, sizeof was) != 0) {
        i_result = -EFAULT;
    }
    return i_result;
}

/*
 * a signal goes only where the sender has a say: to its own processes,
 * to anybody's when the sender is root, and SIGCONT to anybody in its
 * session. a guest able to stop root's programs, init among them, is a
 * guest able to stop the machine
 */
static bool may_signal(const struct process *p_from,
                       const struct process *p_to, int i_sig)
{
    return p_from->uid == 0 || p_from->uid == p_to->uid
           || (i_sig == SIGCONT && p_from->i_sid == p_to->i_sid);
}

/* a sender that stopped itself stops here, not some instructions on */
static void stop_here(void)
{
    struct thread *p_self = sched_current();
    if (p_self != NULL && p_self->stopped) {
        sched_yield();
    }
}

/*
 * to one process, or to a group as minus its pgid, the caller's own
 * group as 0, or everybody the caller may signal but init and itself as
 * -1. signal 0 sends nothing and says whether it could have. -ESRCH when
 * there was nobody there, -EPERM when there was and none of them could
 * be signalled
 */
static int64_t send(int i_pid, int i_sig, int i_code)
{
    if (i_sig < 0 || i_sig >= SIGNAL_MAX) {
        return -EINVAL;
    }
    int i_me = current_pid();
    const struct process *p_me = process_find(i_me);
    if (p_me == NULL) {
        return -ESRCH;
    }
    struct signal_origin origin = {
        .i_code = i_code, .i_pid = i_me, .u_uid = (uint32_t)p_me->uid,
    };

    int arr_pids[MAX_PROCESSES];
    size_t sz_count = 0;
    if (i_pid > 0) {
        /* a thread named for its process is that process */
        int i_of = process_pid_of(i_pid);
        arr_pids[sz_count++] = (process_find(i_pid) == NULL && i_of != 0)
                               ? i_of : i_pid;
    } else if (i_pid == -1) {
        for (size_t sz_at = 0; sz_at < MAX_PROCESSES; sz_at++) {
            const struct process *p = process_at(sz_at);
            if (p == NULL) {
                break;
            }
            if (p->pid != INIT_PID && p->pid != i_me && !p->exited) {
                arr_pids[sz_count++] = p->pid;
            }
        }
    } else {
        int i_pgid = (i_pid == 0) ? p_me->pgid : -i_pid;
        sz_count = process_group_pids(i_pgid, arr_pids, MAX_PROCESSES);
    }

    bool b_found = false;
    bool b_sent = false;
    for (size_t sz_at = 0; sz_at < sz_count; sz_at++) {
        const struct process *p = process_find(arr_pids[sz_at]);
        if (p == NULL || p->exited) {
            continue;
        }
        b_found = true;
        if (!may_signal(p_me, p, i_sig)) {
            continue;
        }
        b_sent = true;
        if (i_sig != 0) {
            process_send_signal(p->pid, i_sig, &origin);
        }
    }
    stop_here();
    return b_sent ? 0 : b_found ? -EPERM : -ESRCH;
}

/*
 * to one thread, raised at it rather than at its process: named alone,
 * or with the process it has to be a thread of, -ESRCH when it is not.
 * who may send one is kill's rule, said of the thread's process
 */
static int64_t send_thread(int i_tgid, int i_tid, int i_sig)
{
    if (i_sig < 0 || i_sig >= SIGNAL_MAX) {
        return -EINVAL;
    }
    int i_me = current_pid();
    const struct process *p_me = process_find(i_me);
    int i_pid = process_pid_of(i_tid);
    const struct process *p = process_find(i_pid);
    if (p_me == NULL || p == NULL || p->exited
        || (i_tgid > 0 && i_pid != i_tgid)) {
        return -ESRCH;
    }
    if (!may_signal(p_me, p, i_sig)) {
        return -EPERM;
    }
    struct signal_origin origin = {
        .i_code = SI_TKILL, .i_pid = i_me, .u_uid = (uint32_t)p_me->uid,
    };
    if (i_sig != 0) {
        process_tkill(i_tid, i_sig, &origin);
    }
    stop_here();
    return 0;
}

int64_t sys_kill(int i_pid, int i_sig)
{
    return send(i_pid, i_sig, SI_USER);
}

int64_t sys_tgkill(int i_tgid, int i_tid, int i_sig)
{
    if (i_tgid <= 0 || i_tid <= 0) {
        return -EINVAL;
    }
    return send_thread(i_tgid, i_tid, i_sig);
}

int64_t sys_tkill(int i_tid, int i_sig)
{
    return (i_tid <= 0) ? -EINVAL : send_thread(0, i_tid, i_sig);
}

/* ITIMER_REAL, in ms: a whole second for what is left of one */
int64_t sys_alarm(uint32_t u_seconds)
{
    uint64_t u_left = 0;
    process_set_timer(current_pid(), (uint64_t)u_seconds * 1000, 0,
                      pit_uptime_ms(), &u_left, NULL);
    return (int64_t)((u_left + 999) / 1000);
}

static uint64_t ms_of(const struct timeval *p_tv)
{
    return (uint64_t)p_tv->tv_sec * 1000 + ((uint64_t)p_tv->tv_usec + 999)
           / 1000;
}

static struct timeval tv_of(uint64_t u_ms)
{
    struct timeval tv = {
        .tv_sec = (int64_t)(u_ms / 1000),
        .tv_usec = (int64_t)(u_ms % 1000) * 1000,
    };
    return tv;
}

/*
 * only the real time one is kept: the others count the time a process
 * runs, which nothing here counts finely enough to fire on
 */
int64_t sys_setitimer(int i_which, uint64_t u_new, uint64_t u_old)
{
    struct itimerval next;
    if (i_which != ITIMER_REAL) {
        return -EINVAL;
    }
    if (copy_from_user(&next, u_new, sizeof next) != 0) {
        return -EFAULT;
    }
    if (next.it_value.tv_sec < 0 || next.it_value.tv_usec < 0
        || next.it_value.tv_usec >= 1000000 || next.it_interval.tv_sec < 0
        || next.it_interval.tv_usec < 0
        || next.it_interval.tv_usec >= 1000000) {
        return -EINVAL;
    }
    uint64_t u_left = 0;
    uint64_t u_every = 0;
    process_set_timer(current_pid(), ms_of(&next.it_value),
                      ms_of(&next.it_interval), pit_uptime_ms(), &u_left,
                      &u_every);
    if (u_old != 0) {
        struct itimerval was = {
            .it_interval = tv_of(u_every), .it_value = tv_of(u_left),
        };
        if (copy_to_user(u_old, &was, sizeof was) != 0) {
            return -EFAULT;
        }
    }
    return 0;
}

int64_t sys_getitimer(int i_which, uint64_t u_value)
{
    if (i_which != ITIMER_REAL) {
        return -EINVAL;
    }
    uint64_t u_left = 0;
    uint64_t u_every = 0;
    process_get_timer(current_pid(), pit_uptime_ms(), &u_left, &u_every);
    struct itimerval now = {
        .it_interval = tv_of(u_every),
        .it_value = tv_of(u_left),
    };
    return (copy_to_user(u_value, &now, sizeof now) == 0) ? 0 : -EFAULT;
}
