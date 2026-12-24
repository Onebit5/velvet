// SPDX-License-Identifier: GPL-2.0-only
/*
 * include/velvet/spinlock.h
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * locks, at last.
 */

/* the design notes for spinlock.h are in docs/subsystems/mm.rst */

#ifndef VELVET_SPINLOCK_H
#define VELVET_SPINLOCK_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/*
 * locks, at last. this kernel spent a long time using `cli` as mutual
 * exclusion, which was correct for one core, since the only thing that
 * could interrupt a critical section was an interrupt. it stopped being
 * correct the moment a second core could run kernel code, and every one of
 * those call sites was quietly reclassified by a change that did not touch
 * any of them.
 *
 * so a real lock, and both halves of the problem at once: a critical
 * section usually needs protecting from this core's own interrupts and
 * from the other cores, and needs both or neither. spin_lock_irq does both
 * and hands back the flags, so it drops into the shape irq_save and
 * irq_restore already had.
 *
 * two locks taken in opposite orders by two cores is a machine that stops
 * with no fault and nothing printed, and the only defence is a rank every
 * lock declares and never violates: a lock may only be taken while holding
 * locks of lower rank. it is checked, not hoped for
 */

/* the order is not invented, it is read off the call graph. */
enum lock_rank {
    /*
     * a pipe is all but the lowest thing there is: it wakes threads and
     * does nothing else at all, so it may be held while reaching up to
     * the scheduler and there is nothing beneath it to reach down to.
     * the one thing under it is the table of fifos, held while one of
     * them has an end of its pipe taken
     */
    LOCK_RANK_FIFO = 1,
    LOCK_RANK_PIPE,
    LOCK_RANK_EVENTFD,          /* an eventfd's count, the same as a pipe */
    /*
     * the threads waiting on futexes, which wake threads and read the
     * word they wait on, a fault in that read taking the memory's lock
     */
    LOCK_RANK_FUTEX,
    LOCK_RANK_MOUNT,            /* the mount table, held to look a name up */
    LOCK_RANK_TTY,              /* a terminal, which takes keys out of input */
    /*
     * a program's memory, which a fault takes wherever the kernel reaches
     * into ring 3, and which takes nothing but the memory under it
     */
    LOCK_RANK_MM,
    /*
     * the pages spaces share, which a fault takes under the memory's
     * lock, and which reads and writes the file they are of under it
     */
    LOCK_RANK_SHARED,
    LOCK_RANK_DEVICE,           /* input, pci, the disk, ramfs */

    LOCK_RANK_CLOCK,
    /*
     * what a process's alarm is set to, held while it is set or stopped
     * and while the process table is looked in for it
     */
    LOCK_RANK_ALARM,
    /*
     * what a timerfd is set to, held while its timer is set or stopped,
     * which its expiry does not take
     */
    LOCK_RANK_TIMERFD,
    /*
     * the timers, whose expiries run under it and wake threads and raise
     * signals: above anything a timer is set under, below what it wakes
     */
    LOCK_RANK_TIMER,
    LOCK_RANK_SCHED,            /* the run queue */
    LOCK_RANK_PROCESS,          /* the process table, which sched reaches into */
    LOCK_RANK_HEAP,             /* slab, and kmalloc above it */
    LOCK_RANK_PMM,              /* which the heap calls into, never the reverse */
    LOCK_RANK_PRINT,            /* anything may print; printing takes nothing */
};

struct spinlock {
    volatile uint32_t held;
    const char *name;
    enum lock_rank rank;

    volatile uint32_t owner;

    volatile uint64_t contended;

    bool warned;                /* an out-of-order take, reported once */

    volatile uint32_t listed;
};

#define SPINLOCK(nm, rk) { 0, nm, rk, ~0u, 0, false, 0 }

void spin_init(struct spinlock *l, const char *name, enum lock_rank rank);

/*
 * the same for a lock inside something that is made and freed again, an
 * address space's among them: checked like any other and never listed,
 * since the list would outlive it
 */
void spin_init_unlisted(struct spinlock *l, const char *name,
                        enum lock_rank rank);

/*
 * the workhorse: interrupts off *and* the lock held, because a section
 * that needs one almost always needs the other. returns the flags to
 * hand back
 */
uint64_t spin_lock_irq(struct spinlock *l);
void spin_unlock_irq(struct spinlock *l, uint64_t flags);

/* when interrupts are already off, or cannot matter */
void spin_lock(struct spinlock *l);
void spin_unlock(struct spinlock *l);

void spin_abandon_all(void);

size_t spin_count(void);
const struct spinlock *spin_at(size_t index);

#endif
