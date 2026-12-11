// SPDX-License-Identifier: GPL-2.0-only
/*
 * include/velvet/thread.h
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * threads, their stacks, and their states.
 */

/* the design notes for thread.h are in docs/subsystems/mm.rst */

#ifndef VELVET_THREAD_H
#define VELVET_THREAD_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include <asm/thread.h>
#include <velvet/timer.h>

struct addrspace;
struct thread;

/*
 * a thread waiting on one queue. a thread waits on as many queues as it
 * has entries on, and the first of them to be woken wakes it. an entry
 * is the waiter's, in the thread or on its stack, and stays on its
 * queue until it is woken off it or the wait ends
 */
struct wait_entry {
    struct thread *p_thread;
    struct wait_entry *p_next;          /* along the queue */
    struct wait_entry **pp_prev;        /* what points at it, NULL off one */
    struct wait_entry *p_also;          /* the waiter's next entry */
};

/* a place for threads to wait for something that is not a clock */
struct waitq {
    struct wait_entry *p_head;
};

#define THREAD_NAME_MAX  16
#define THREAD_STACK_PAGES 4        /* 16k of kernel stack each, plenty */

enum thread_state {
    THREAD_READY,       /* wants the cpu */
    THREAD_RUNNING,     /* has the cpu */
    THREAD_SLEEPING,    /* waiting for a tick to come around */
    THREAD_BLOCKED,     /* parked on a waitq until somebody says otherwise */
    THREAD_DEAD,        /* finished, waiting to be reaped */
};

struct kcapture;

/*
 * what something has had of the cpus: the ticks it ran for, by where
 * each found it, in ring 3 or in the kernel on its behalf, and how often
 * it left one, to wait for something or because it was taken from it. a
 * tick is the timer's, so the time is sampled rather than measured, the
 * way every unix has always told user time from system time
 */
struct cpu_usage {
    uint64_t u_user;
    uint64_t u_system;
    uint64_t u_waited;
    uint64_t u_preempted;
};

/* p_more added to p_to */
static inline void cpu_usage_add(struct cpu_usage *p_to,
                                 const struct cpu_usage *p_more)
{
    p_to->u_user += p_more->u_user;
    p_to->u_system += p_more->u_system;
    p_to->u_waited += p_more->u_waited;
    p_to->u_preempted += p_more->u_preempted;
}

struct thread {
    uint64_t sp;

    uint64_t stack_phys;        /* what the pmm gave the kernel, for giving back */
    size_t   stack_pages;

    enum thread_state state;

    bool     stopped;

    /*
     * when its wait ends if nothing it waits for comes first, ms since
     * boot, 0 for never, and the timer that ends it then
     */
    uint64_t u_wake_at;
    struct ktimer wake_timer;

    struct cpu_usage cpu;       /* what it has had of the cpus */
    int      i_last_cpu;        /* the core it ran on last, or is on */

    void (*entry)(void *);
    void *arg;

    /*
     * ring 3 threads only. the address space owns every page in its
     * lower half, the program's image and its stack alike, so
     * there is nothing else to free by hand. each thread of a process
     * holds a use of the one space they share
     */
    struct addrspace *space;

    int  id;

    unsigned console;

    char name[THREAD_NAME_MAX];

    int  on_cpu;

    bool from_heap;

    struct thread *next;        /* circular run queue */

    /*
     * the queues it waits on, by an entry on each chained through
     * p_also; whether it is in a wait, from the first queue or time
     * limit of one to its end; and whether anything has woken that wait.
     * a wake that comes before the sleep it was for is kept, and that
     * sleep does not happen: so a caller may go on its queues, let go of
     * its own lock and sleep, and lose nothing in between
     */
    struct wait_entry *p_waits;
    struct wait_entry own_entry;    /* the one waitq_enqueue puts it on by */
    bool b_waiting;
    bool b_woken;

    int pid;
    int i_tid;                  /* which of the process's threads it is */

    /* where this thread's kprintf goes instead of the screen, while set. */
    struct kcapture *p_capture;

    /*
     * how many interrupt handlers this thread is inside. a handler runs on
     * whichever thread it interrupted, so without this its prints would
     * land in that thread's capture. counted on the thread rather than the
     * core because a handler can switch threads before it returns
     */
    unsigned u_in_interrupt;

    /*
     * what the architecture keeps for the thread while it is off the cpu,
     * beyond what the switch leaves on its stack: on x86_64 the fpu's
     * registers and the fs base
     */
    struct thread_arch arch;
};

const char *thread_state_name(enum thread_state s);

void thread_set_name(struct thread *t, const char *name);

struct thread *thread_create(const char *name, void (*entry)(void *), void *arg);

struct thread *thread_create_parked(const char *name, void (*entry)(void *),
                                    void *arg);

void thread_free(struct thread *t);

void thread_free_stack(struct thread *t);

/* the memory every thread's kernel stack holds, its guard page included */
uint64_t thread_stack_bytes(void);

/* leave, with something to say about how it went. never returns */
void thread_exit(int code) __attribute__((noreturn));

#endif
