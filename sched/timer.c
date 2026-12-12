// SPDX-License-Identifier: GPL-2.0-only
/*
 * sched/timer.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the kernel's timers, kept in the order they are due.
 */

#include <velvet/timer.h>
#include <velvet/spinlock.h>

#include <stddef.h>

/*
 * every timer that is on, soonest first, so the tick looks at the head
 * and stops at the first that is not due, however many there are. the
 * expiries run under this lock, which is what makes a timer stopped a
 * timer not going off either
 */
static struct spinlock s_timer_lock = SPINLOCK("timer", LOCK_RANK_TIMER);
static struct ktimer *s_p_first;

/* off the list, if it is on it. the lock is held */
static void unlink(struct ktimer *p_timer)
{
    if (p_timer->pp_prev == NULL) {
        return;
    }
    *p_timer->pp_prev = p_timer->p_next;
    if (p_timer->p_next != NULL) {
        p_timer->p_next->pp_prev = p_timer->pp_prev;
    }
    p_timer->p_next = NULL;
    p_timer->pp_prev = NULL;
}

/*
 * onto the list at its place, after every timer due no later, so two due
 * at once go off in the order they were set. the lock is held
 */
static void link(struct ktimer *p_timer)
{
    struct ktimer **pp_at = &s_p_first;
    while (*pp_at != NULL && (*pp_at)->u_due <= p_timer->u_due) {
        pp_at = &(*pp_at)->p_next;
    }
    p_timer->p_next = *pp_at;
    p_timer->pp_prev = pp_at;
    if (*pp_at != NULL) {
        (*pp_at)->pp_prev = &p_timer->p_next;
    }
    *pp_at = p_timer;
}

/* the lock is held */
static struct timer_setting setting_of(const struct ktimer *p_timer)
{
    struct timer_setting s = { 0 };
    if (p_timer->pp_prev != NULL) {
        s.b_on = true;
        s.u_due = p_timer->u_due;
    }
    return s;
}

struct timer_setting timer_set(struct ktimer *p_timer, uint64_t u_due)
{
    uint64_t u_flags = spin_lock_irq(&s_timer_lock);
    struct timer_setting was = setting_of(p_timer);
    unlink(p_timer);
    p_timer->u_due = u_due;
    link(p_timer);
    spin_unlock_irq(&s_timer_lock, u_flags);
    return was;
}

struct timer_setting timer_stop(struct ktimer *p_timer)
{
    uint64_t u_flags = spin_lock_irq(&s_timer_lock);
    struct timer_setting was = setting_of(p_timer);
    unlink(p_timer);
    spin_unlock_irq(&s_timer_lock, u_flags);
    return was;
}

struct timer_setting timer_read(const struct ktimer *p_timer)
{
    uint64_t u_flags = spin_lock_irq(&s_timer_lock);
    struct timer_setting now = setting_of(p_timer);
    spin_unlock_irq(&s_timer_lock, u_flags);
    return now;
}

void timer_run(uint64_t u_now)
{
    uint64_t u_flags = spin_lock_irq(&s_timer_lock);
    while (s_p_first != NULL && s_p_first->u_due <= u_now) {
        struct ktimer *p_timer = s_p_first;
        unlink(p_timer);
        p_timer->expire(p_timer->p_arg);
    }
    spin_unlock_irq(&s_timer_lock, u_flags);
}

uint64_t timer_forward(uint64_t *p_due, uint64_t u_every, uint64_t u_now)
{
    if (*p_due > u_now) {
        return 0;
    }
    uint64_t u_beats = (u_now - *p_due) / u_every + 1;
    *p_due += u_beats * u_every;
    return u_beats;
}
