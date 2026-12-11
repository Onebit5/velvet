// SPDX-License-Identifier: GPL-2.0-only
/*
 * include/velvet/timer.h
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the kernel's timers: something to be done at a time, kept in the
 * order the times come.
 */

/* the design notes for timer.h are in docs/subsystems/sched.rst */

#ifndef VELVET_TIMER_H
#define VELVET_TIMER_H

#include <stdint.h>
#include <stdbool.h>

/*
 * a time, in ms since boot, and what is done when it comes. the timer is
 * its owner's memory, on the list from timer_set until it goes off or
 * timer_stop. it goes off once: one that repeats is set again by its
 * owner, from when it was due, as what it raised is taken
 */
struct ktimer {
    uint64_t u_due;
    /*
     * done from the tick, under the list's lock: it may wake a thread or
     * raise a signal, and may not set or stop a timer, this one or any
     * other
     */
    void (*expire)(void *p_arg);
    void *p_arg;
    struct ktimer *p_next;
    struct ktimer **pp_prev;    /* what points at it, NULL while it is off */
};

/* what a timer is set to: whether it is on, and when it is due */
struct timer_setting {
    bool b_on;
    uint64_t u_due;
};

/*
 * on, due at u_due, whether it was on or not: what it was set to before,
 * read under the same hold of the lock
 */
struct timer_setting timer_set(struct ktimer *p_timer, uint64_t u_due);

/*
 * off, and what it was set to. an expiry already running is finished by
 * the time this returns, so the timer's memory is its owner's again
 */
struct timer_setting timer_stop(struct ktimer *p_timer);

struct timer_setting timer_read(const struct ktimer *p_timer);

/* every timer due by u_now gone off, soonest first: the tick's */
void timer_run(uint64_t u_now);

/*
 * *p_due moved on by whole u_every to the first of its times after
 * u_now, and how many it moved, 0 for one already after it: the next
 * time of something that repeats on a beat, and how many beats went by
 */
uint64_t timer_forward(uint64_t *p_due, uint64_t u_every, uint64_t u_now);

#endif
