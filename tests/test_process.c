// SPDX-License-Identifier: GPL-2.0-only
/*
 * tests/test_process.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * the process table: the one structure whose job is to outlive things.
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdlib.h>

/* what the lock complains through */
void kprintf(const char *fmt, ...)
{
    (void)fmt;
}
void panic(const char *fmt, ...)
{
    printf("PANIC: ");
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n");
    exit(1);
}

#include <stdbool.h>

#include <velvet/process.h>

/* the host's stdlib.h has these too, the same numbers spelt otherwise */
#undef WNOHANG
#undef WUNTRACED
#undef WSTOPPED
#undef WEXITED
#undef WCONTINUED
#undef WNOWAIT
#include <uapi/velvet/wait.h>
#include <uapi/velvet/errno.h>

/*
 * files are counted here rather than made: the table under test only
 * takes and lets go of references, and these say how many it holds
 */
#include <velvet/file.h>

/* an action of just a handler, or SIG_DEFAULT or SIG_IGNORE */
static void set_handler(struct signal_state *p_s, int i_sig, uint64_t u_at)
{
    struct sigaction act = { .sa_handler = u_at };
    signal_set_action(p_s, i_sig, &act);
}
/* the table grows off the heap once a process wants past its slot's room */
static int s_i_tables;
void *kmalloc(size_t sz_bytes)
{
    s_i_tables++;
    return malloc(sz_bytes);
}
void kfree(void *p_mem)
{
    s_i_tables -= (p_mem != NULL) ? 1 : 0;
    free(p_mem);
}

static int s_i_released;
void file_get(struct file *p_file)
{
    p_file->u_refs++;
}
void file_put(struct file *p_file)
{
    if (p_file != NULL && --p_file->u_refs == 0) {
        s_i_released++;
    }
}

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

/*
 * raising a signal has to *wake* the process, or one sent to
 * a program blocked on a read arrives whenever that read happens to
 * finish, which for a program waiting on the keyboard is never. the
 * waking is the scheduler's, and the scheduler is not what this suite is
 * about, so it is counted here rather than performed
 */
static int wakes;
/* no thread is running here: the table is asked about from outside */
struct thread *sched_current(void)
{
    return NULL;
}

void sched_wake_thread(int id)
{
    (void)id; wakes++;
}

/* and the queues a process's threads wait on, the last one woken kept */
static struct waitq *s_p_woken_queue;
void waitq_wake_all(struct waitq *q)
{
    s_p_woken_queue = q;
}

/*
 * the clock a repeating alarm is set again by, as its signal is taken:
 * the suite's to move, as it moves the timers' with timer_run
 */
static uint64_t s_u_now;
uint64_t pit_uptime_ms(void)
{
    return s_u_now;
}

/* which thread was last stopped or let go, and which way */
static int s_i_stopped_id;
static bool s_b_stopped;
void sched_set_stopped(int i_id, bool b_stopped)
{
    s_i_stopped_id = i_id;
    s_b_stopped = b_stopped;
}

/* a session's leader ending is told to the terminals, counted here */
static int s_i_ended_sid;
void tty_session_ended(int i_sid)
{
    s_i_ended_sid = i_sid;
}

int main(void)
{
    /*
     * first in the file, and that is not tidiness: this table hands out
     * pids in order from 1, so the only way to have a *real* process 1
     * to test against is to make it before anything else, which is
     * exactly what the machine does, and the reason pid 1 can be relied
     * on as the number reparenting points at.
     *
     * the problem being solved: a process that has ended and not been
     * collected is holding one of thirty-two slots. normally its parent
     * collects it, that is what `wait` is, but a parent can die
     * first, and then the exit code is addressed to nobody and the slot
     * is held forever. so children are reparented to init as their
     * parent goes, and init collects them.
     *
     * which ones is the delicate part, and it is most of what is below
     */

    int p1 = process_create("init", 0, 0, false, 0);
    CHECK(p1 == INIT_PID,
          "the first process is pid 1, which is what makes 1 a number "
          "reparenting can be written against");

    int mother   = process_create("mother", 0, 0, false, 0);
    int kid      = process_create("kid", mother, 0, false, 0);
    int grandkid = process_create("grandkid", kid, 0, false, 0);

    CHECK(process_find(kid)->parent == mother, "a child knows its parent");

    process_exited(mother, 0, 100);
    CHECK(process_find(kid)->parent == INIT_PID,
          "and when the parent dies the child becomes init's");
    CHECK(process_find(grandkid)->parent == kid,
          "but only its own children, reparenting one generation at a "
          "time, or a whole tree moves every time anybody in it dies");

    process_exited(kid, 7, 110);
    CHECK(process_find(grandkid)->parent == INIT_PID,
          "and its own children move up in turn");
    process_collect(kid, NULL);

    /*
     * a parent that ended before its child was made had already handed
     * its children on, so the child has to be init's from birth, or
     * nobody would ever collect it
     */
    int late = process_create("late", mother, 0, false, 0);
    CHECK(process_find(late)->parent == INIT_PID,
          "a child born to a parent that has ended is init's");
    process_exited(late, 0, 205);
    process_collect(late, NULL);

    int ghost = process_create("ghost", 0, 0, false, 0);
    process_exited(ghost, 0, 200);
    process_collect(ghost, NULL);       /* gone from the table altogether */

    int left_behind = process_create("left behind", ghost, 0, false, 0);
    CHECK(process_find(left_behind)->parent == INIT_PID,
          "and so is one born to a parent that is not there at all");
    process_exited(left_behind, 0, 210);
    process_collect(left_behind, NULL);

    process_exited(grandkid, 0, 220);
    process_collect(grandkid, NULL);
    process_collect(mother, NULL);

    /* init's parent is 0: kmain started it, and kmain is not a process */
    process_exited(p1, 0, 300);
    CHECK(process_find(p1)->parent == 0, "init's parent is nobody");
    process_collect(p1, NULL);

    CHECK(process_count() == 0, "and the table is empty for what follows");


    /*
     * a process that ends keeps what it had open in its slots, for
     * process_fds_release to let go of with no lock held
     */
    {
        struct file pipe_end = { .u_refs = 1 };
        struct file memory_file = { .u_refs = 1 };
        struct file *p_old = NULL;
        int i_writer = process_create("bin/writer", 0, 0, false, 400);

        process_fd_replace(i_writer, FD_STDOUT, &pipe_end, false, &p_old);
        process_fd_add(i_writer, &memory_file, 0, false);
        process_exited(i_writer, 0, 410);
        CHECK(process_fd_count(i_writer) == 2 && pipe_end.u_refs == 1,
              "an exited process still holds what it had open");
        process_fds_release(i_writer);
        CHECK(process_fd_count(i_writer) == 0 && pipe_end.u_refs == 0
              && memory_file.u_refs == 0,
              "until its descriptors are released, which puts each file");
        process_collect(i_writer, NULL);
    }

    /*
     * a fault's signal cannot be refused: one the program ignored or
     * blocked goes back to its default, so the program dies of it rather
     * than returning to the same instruction to fault again forever
     */
    {
        int i_busy = process_create("busy", 0, 0, false, 600);
        struct signal_state *p_sig = process_signal_state(i_busy);
        struct signal_thread *p_thr = process_thread_signals(i_busy);

        set_handler(p_sig, SIGSEGV, SIG_IGNORE);
        process_force_signal(i_busy, SIGSEGV, NULL);
        CHECK(signal_action_for(p_sig, SIGSEGV) == SIGNAL_ACTION_TERMINATE
              && (p_thr->own.u_pending & SIGNAL_BIT(SIGSEGV)),
              "an ignored SIGSEGV is raised all the same, to end it");
        CHECK(p_sig->shared.u_pending == 0,
              "at the thread that made the fault, not at its process");
        p_thr->own.u_pending = 0;
        p_thr->u_blocked |= SIGNAL_BIT(SIGILL);
        process_force_signal(i_busy, SIGILL, NULL);
        CHECK(!(p_thr->u_blocked & SIGNAL_BIT(SIGILL))
              && process_interrupt_pending(i_busy),
              "a blocked SIGILL is unblocked and delivered");
        p_thr->own.u_pending = 0;
        set_handler(p_sig, SIGFPE, 0x401000);
        process_force_signal(i_busy, SIGFPE, NULL);
        CHECK(signal_action_for(p_sig, SIGFPE) == SIGNAL_ACTION_HANDLER,
              "and a handled one keeps its handler");
        process_exited(i_busy, 0, 610);
        process_collect(i_busy, NULL);
    }

    /*
     * stop and continue act when sent, since a stopped thread never runs
     * to take a pending SIGCONT, and a wait that asks is told of a stop
     * once. a stop that is ignored or blocked does nothing here
     */
    {
        int i_parent = process_create("sh", 0, 0, false, 500);
        int i_job = process_create("job", i_parent, 0, false, 500);
        int i_status = 0;
        bool b_ended = true;

        process_set_thread(i_job, 77);
        process_signal(i_job, SIGSTOP);
        CHECK(s_i_stopped_id == 77 && s_b_stopped,
              "SIGSTOP stops the thread when it is sent");
        CHECK(!(process_signal_state(i_job)->shared.u_pending
                & SIGNAL_BIT(SIGSTOP)),
              "and leaves nothing pending to act on again");
        CHECK(process_reportable(i_parent, -1, WUNTRACED | WNOWAIT, &i_status,
                                 &b_ended) == i_job
              && i_status == W_STOPCODE(SIGSTOP),
              "a wait that asks about stops is told, WNOWAIT leaving it");
        CHECK(process_reportable(i_parent, -1, WUNTRACED, &i_status,
                                 &b_ended) == i_job && !b_ended,
              "to be told again");
        CHECK(process_reportable(i_parent, i_job, WUNTRACED, &i_status,
                                 &b_ended) == 0, "once");
        CHECK(process_reportable(i_parent, i_job, 0, &i_status, &b_ended)
              == 0, "and one that does not ask is not told at all");

        process_signal(i_job, SIGCONT);
        CHECK(s_i_stopped_id == 77 && !s_b_stopped,
              "SIGCONT lets it go when it is sent");
        CHECK(process_reportable(i_parent, i_job, WCONTINUED, &i_status,
                                 &b_ended) == i_job && i_status == W_CONTINUED,
              "and a wait that asks is told it was continued");

        s_i_stopped_id = 0;
        set_handler(process_signal_state(i_job), SIGTSTP, SIG_IGNORE);
        process_signal(i_job, SIGTSTP);
        CHECK(s_i_stopped_id == 0, "an ignored SIGTSTP stops nothing");
        set_handler(process_signal_state(i_job), SIGTSTP, SIG_DEFAULT);
        process_thread_signals(i_job)->u_blocked |= SIGNAL_BIT(SIGTSTP);
        s_p_woken_queue = NULL;
        process_signal(i_job, SIGTSTP);
        CHECK(s_i_stopped_id == 0
              && (process_signal_state(i_job)->shared.u_pending
                  & SIGNAL_BIT(SIGTSTP)),
              "and a blocked one waits, pending, for delivery");
        CHECK(s_p_woken_queue != NULL
              && s_p_woken_queue == process_raised(i_job)
              && process_raised(i_job) != process_raised(i_parent),
              "and wakes whoever waits for any signal raised at it");

        CHECK(process_reportable(i_parent, 4040, WUNTRACED, &i_status,
                                 &b_ended) == -ECHILD,
              "a pid that is not a child is ECHILD");
        process_exited(i_job, W_EXITCODE(3, 0), 510);
        CHECK(process_reportable(i_parent, -1, WUNTRACED, &i_status,
                                 &b_ended) == i_job
              && b_ended && i_status == W_EXITCODE(3, 0),
              "and an ended child is told with its code");
        process_collect(i_job, NULL);
        process_exited(i_parent, 0, 510);
        process_collect(i_parent, NULL);
    }

    /*
     * a forked child is its parent's copy in everything it holds, and
     * owes nothing its parent had pending
     */
    {
        int i_parent = process_create("sh", 0, 1000, false, 700);
        int i_child = process_create("sh", i_parent, 1000, false, 700);
        struct signal_state *p_parent = process_signal_state(i_parent);
        struct signal_state *p_child = process_signal_state(i_child);
        uint64_t u_flags;

        process_set_cwd(i_parent, "/work");
        process_set_pgid(i_parent, 77);
        struct process *p_slot = process_lock_slot(i_parent, &u_flags);
        p_slot->u_umask = 077;
        p_slot->arr_limits[RLIMIT_NOFILE].rlim_cur = 20;
        p_slot->arr_groups[0] = 50;
        p_slot->i_groups = 1;
        process_unlock_slot(u_flags);
        set_handler(p_parent, SIGINT, SIG_IGNORE);
        set_handler(p_parent, SIGUSR1, 0x401234);
        process_thread_signals(i_parent)->u_blocked = SIGNAL_BIT(SIGALRM);
        process_signal(i_parent, SIGTERM);

        process_inherit(i_child, i_parent);
        const struct process *p_kid = process_find(i_child);
        CHECK(strcmp(process_cwd(i_child), "/work") == 0
              && process_pgid(i_child) == 77
              && p_kid->i_sid == process_find(i_parent)->i_sid,
              "a child stands where its parent does, in its job and "
              "session");
        CHECK(p_kid->u_umask == 077
              && p_kid->arr_limits[RLIMIT_NOFILE].rlim_cur == 20
              && p_kid->i_groups == 1 && p_kid->arr_groups[0] == 50,
              "with its umask, limits and groups");
        CHECK(p_child->arr_action[SIGINT].sa_handler == SIG_IGNORE
              && p_child->arr_action[SIGUSR1].sa_handler == 0x401234
              && process_thread_signals(i_child)->u_blocked
                 == SIGNAL_BIT(SIGALRM),
              "and what it does with each signal");
        CHECK(p_child->shared.u_pending == 0
              && process_thread_signals(i_child)->own.u_pending == 0,
              "but nothing that was pending");

        process_exited(i_child, 0, 710);
        process_collect(i_child, NULL);
        process_exited(i_parent, 0, 710);
        process_collect(i_parent, NULL);
    }

    int pid = process_create("bin/hello", 0, 0, false, 1000);
    CHECK(pid > 0, "a process gets a pid");
    CHECK(process_count() == 1, "and occupies a slot");

    const struct process *p = process_find(pid);
    CHECK(p != NULL && strcmp(p->name, "bin/hello") == 0, "with its name");
    CHECK(p->started_ms == 1000, "and when it began");
    CHECK(!p->exited, "and it has not finished");

    process_set_thread(pid, 7);
    CHECK(process_thread(pid) == 7, "the test can note which thread runs it");

    /* collecting one that is still running must not succeed */
    int code = 999;
    CHECK(!process_collect(pid, &code), "a running process cannot be collected");
    CHECK(code == 999, "and the code is left alone");
    CHECK(process_count() == 1, "and it keeps its slot");


    process_exited(pid, 42, 1500);
    p = process_find(pid);
    CHECK(p->exited && p->i_wait_status == 42, "the code is recorded");
    CHECK(p->ended_ms == 1500, "and when");
    CHECK(process_thread(pid) == 0, "and the thread is forgotten, being gone");
    CHECK(process_count() == 1,
          "the slot stays occupied, this is the zombie, and the point");

    CHECK(process_collect(pid, &code) && code == 42, "collecting yields the code");
    CHECK(process_count() == 0, "and frees the slot");
    CHECK(process_find(pid) == NULL, "the pid means nothing afterwards");
    CHECK(!process_collect(pid, &code), "and cannot be collected twice");


    int a = process_create("one", 0, 0, false, 0);
    int b = process_create("two", a, 0, false, 0);
    CHECK(a != b, "two processes get different pids");
    CHECK(b > a, "and later ones are later");
    CHECK(process_find(b)->parent == a, "a parent is remembered");

    process_exited(a, 0, 10);
    process_collect(a, NULL);
    int c = process_create("three", 0, 0, false, 0);
    CHECK(c != a && c != b, "a freed slot does not hand back the old pid");
    CHECK(process_collect(a, NULL) == false,
          "and the collected pid stays meaningless");

    /* collecting with a NULL code pointer is allowed */
    process_exited(b, 3, 20);
    CHECK(process_collect(b, NULL), "a caller may not care what the code was");

    process_exited(c, 0, 0);
    process_collect(c, NULL);
    CHECK(process_count() == 0, "table empty again");


    int k = process_create("victim", 0, 0, false, 0);
    process_exited(k, PROCESS_KILLED, 5);
    CHECK(process_find(k)->i_wait_status == PROCESS_KILLED,
          "a kill is recorded");

    /*
     * a process already on its way out must keep its first answer,
     * otherwise a kill racing a clean exit rewrites history
     */
    process_exited(k, 0, 9);
    CHECK(process_find(k)->i_wait_status == PROCESS_KILLED,
          "the first ending is the true one");
    CHECK(process_find(k)->ended_ms == 5, "including when it happened");
    process_collect(k, NULL);


    int ids[4];
    for (int i = 0; i < 4; i++) {
        char name[8] = { 'p', (char)('0' + i), 0 };
        ids[i] = process_create(name, 0, 0, false, 0);
    }
    CHECK(process_count() == 4, "four in the table");

    size_t seen = 0;
    for (size_t i = 0; process_at(i) != NULL; i++) {
        seen++;
    }
    CHECK(seen == 4, "and the walk finds all four");

    /* a hole in the middle must not stop the walk */
    process_exited(ids[1], 0, 0);
    process_collect(ids[1], NULL);
    seen = 0;
    for (size_t i = 0; process_at(i) != NULL; i++) {
        seen++;
    }
    CHECK(seen == 3, "a freed slot in the middle is skipped, not fatal");

    for (int i = 0; i < 4; i++) {
        process_exited(ids[i], 0, 0);
        process_collect(ids[i], NULL);
    }


    int made = 0;
    for (int i = 0; i < MAX_PROCESSES + 4; i++) {
        if (process_create("crowd", 0, 0, false, 0) != 0) {
            made++;
        }
    }
    CHECK(made == MAX_PROCESSES, "the table fills to exactly its size");
    CHECK(process_create("one too many", 0, 0, false, 0) == 0,
          "and then says no rather than trampling somebody");

    /* empty it again, or everything below would be testing a full table */
    for (;;) {
        const struct process *q = process_at(0);
        if (q == NULL) break;
        process_exited(q->pid, 0, 0);
        process_collect(q->pid, NULL);
    }
    CHECK(process_count() == 0, "and empties again");


    CHECK(process_find(0) == NULL, "pid 0 is not a process");
    CHECK(process_find(-1) == NULL, "nor is a negative one");
    CHECK(!process_collect(0, NULL), "and neither can be collected");

    /* a job is a group, and everything the terminal does it does to a whole one. */
    {
        int a = process_create("cat", 0, 0, false, 0);
        int b = process_create("grep", 0, 0, false, 0);
        int c = process_create("wc", 0, 0, false, 0);
        process_set_thread(a, 31);
        process_set_thread(b, 32);
        process_set_thread(c, 33);

        CHECK(process_pgid(a) == a,
              "a process is its own group until told otherwise, which is "
              "what a command typed on its own is");

        process_set_pgid(b, a);
        process_set_pgid(c, a);
        CHECK(process_pgid(b) == a && process_pgid(c) == a,
              "and a pipeline joins the first one's");

        int ids[8];
        size_t n = process_group_pids(a, ids, 8);
        CHECK(n == 3, "all three are in the group");

        process_signal_group(a, SIGINT);
        CHECK(process_interrupt_pending(a) && process_interrupt_pending(b)
              && process_interrupt_pending(c),
              "and one SIGINT to the group reaches every one of them");

        /*
         * a member that has ended is not one to stop, continue or
         * interrupt, and asking the scheduler about its thread after
         * the reaper has been through would be asking about nothing
         */
        process_exited(b, 0, 0);
        n = process_group_pids(a, ids, 8);
        CHECK(n == 2, "a process that ended is not in the group any more");

        process_exited(a, 0, 0);
        process_exited(c, 0, 0);
        n = process_group_pids(a, ids, 8);
        CHECK(n == 0, "and the group is over once the last of it has gone");

        /* the array is filled to what it can hold and no further */
        CHECK(process_group_pids(a, ids, 0) == 0,
              "and asking for none gets none rather than a scribble");

        process_collect(a, NULL);
        process_collect(b, NULL);
        process_collect(c, NULL);
    }


    /* the descriptor table: numbers for files, shared rather than copied */
    {
        struct file files[8];
        struct file *p_old = NULL;
        int fp = process_create("reader", 0, 0, false, 0);

        memset(files, 0, sizeof files);
        for (size_t i = 0; i < 8; i++) {
            files[i].u_refs = 1;
        }
        CHECK(process_fd_count(fp) == 0,
              "a new process holds nothing until it is given something");

        CHECK(process_fd_add(fp, &files[0], 0, false) == 0
              && process_fd_add(fp, &files[1], 0, false) == 1
              && process_fd_add(fp, &files[2], 5, false) == 5,
              "a file goes at the lowest free descriptor from where asked");
        CHECK(process_fd_count(fp) == 3, "and each is counted");

        struct file *p_got = process_fd_file(fp, 1);
        CHECK(p_got == &files[1] && files[1].u_refs == 2,
              "looking one up hands back its file, with a reference");
        file_put(p_got);
        CHECK(process_fd_file(fp, 2) == NULL && process_fd_file(fp, 99) == NULL
              && process_fd_file(fp, -1) == NULL,
              "and nothing for one not open, out of range, or negative");

        file_get(&files[0]);
        CHECK(process_fd_replace(fp, 5, &files[0], false, &p_old) == 0
              && p_old == &files[2] && files[0].u_refs == 2,
              "one file can be at two descriptors, what was there handed "
              "back to be put");
        file_put(p_old);
        CHECK(files[2].u_refs == 0, "and put, it is let go of");
        CHECK(process_fd_replace(fp, process_fd_limit(fp), &files[3], false,
                                 &p_old) == -EBADF
              && process_fd_replace(fp, -1, &files[3], false, &p_old)
                 == -EBADF
              && p_old == NULL && files[3].u_refs == 1,
              "a descriptor past the limit is refused, nothing changed");

        CHECK(process_fd_take(fp, 1) == &files[1]
              && process_fd_take(fp, 1) == NULL,
              "closing takes the file out once, and only once");
        file_put(&files[1]);

        /* what a child is given: the same files, not copies of them */
        int child = process_create("child", fp, 0, false, 0);
        CHECK(process_fds_inherit(child, fp) && files[0].u_refs == 4
              && process_fd_file(child, 5) == &files[0],
              "a child holds its parent's files, each with one more holder");
        file_put(&files[0]);
        process_fds_release(child);
        CHECK(files[0].u_refs == 4,
              "and keeps them while it has not ended, whichever of its "
              "threads let go");
        process_exited(child, 0, 0);
        process_fds_release(child);
        CHECK(files[0].u_refs == 2, "and lets go of them when it ends");
        process_collect(child, NULL);
        process_exited(child, 0, 0);
        process_collect(child, NULL);

        /* the ones marked close-on-exec go when it runs another program */
        CHECK(process_fd_add(fp, &files[4], 0, true) == 1,
              "a descriptor can be marked to close on exec");
        process_fds_exec(fp);
        CHECK(process_fd_file(fp, 1) == NULL && files[4].u_refs == 0,
              "and closes when the process runs another program");
        p_got = process_fd_file(fp, 0);
        CHECK(p_got == &files[0], "while the rest stay open");
        file_put(p_got);

        /* past the room in its slot, as far as its limit says */
        uint64_t u_flags;
        struct process *p_slot = process_lock_slot(fp, &u_flags);
        p_slot->arr_limits[RLIMIT_NOFILE].rlim_cur = 200;
        process_unlock_slot(u_flags);
        struct process_view view = { 0 };
        CHECK(process_view(fp, 0, &view) && view.i_fd_room == FDS_FIRST
              && s_i_tables == 0,
              "a process starts with the room its slot holds");
        static struct file s_arr_spare[200];
        int i_opened = 0;
        for (int i = 0; i < 200; i++) {
            s_arr_spare[i].u_refs = 1;
            if (process_fd_add(fp, &s_arr_spare[i], 0, i == 150) >= 0) {
                i_opened++;
            }
        }
        memset(&view, 0, sizeof view);
        CHECK(i_opened == 198 && process_fd_count(fp) == 200
              && process_fd_file(fp, 199) == &s_arr_spare[197]
              && process_view(fp, 0, &view) && view.i_fd_room == 256
              && view.sz_fds == 200 && s_i_tables == 1,
              "it fills to exactly its limit, the table grown to hold it");
        file_put(&s_arr_spare[197]);
        CHECK(process_fd_add(fp, &files[3], 0, false) == -EMFILE
              && files[3].u_refs == 1,
              "and then says so, leaving the file the caller's");
        CHECK(process_fd_cloexec(fp, 152, -1) == 1
              && process_fd_cloexec(fp, 151, -1) == 0,
              "a descriptor past the slot's room keeps its close-on-exec");

        /* a child's table holds what is open, up to the highest */
        file_put(process_fd_take(fp, 199));
        file_put(process_fd_take(fp, 198));
        int i_kid = process_create("kid", fp, 0, false, 0);
        memset(&view, 0, sizeof view);
        CHECK(process_fds_inherit(i_kid, fp) && process_view(i_kid, 0, &view)
              && view.sz_fds == 198 && view.i_fd_room == 256
              && process_fd_cloexec(i_kid, 152, -1) == 1
              && s_arr_spare[150].u_refs == 2,
              "a child holds every one, past the slot's room too");
        process_fds_exec(i_kid);
        CHECK(process_fd_file(i_kid, 152) == NULL
              && s_arr_spare[150].u_refs == 1 && process_fd_count(i_kid) == 197,
              "and the one marked closes when it runs another program");
        process_exited(i_kid, 0, 0);
        process_fds_release(i_kid);
        memset(&view, 0, sizeof view);
        CHECK(process_view(i_kid, 0, &view) && view.i_fd_room == FDS_FIRST
              && s_i_tables == 1,
              "and ended, its table goes back to the slot's room");
        process_collect(i_kid, NULL);

        /* the last batch closed as it ends ending on the table's last slot */
        static struct file s_arr_full[128];
        int i_full = process_create("full", 0, 0, false, 0);
        int i_held = 0;
        for (int i = 0; i < 128; i++) {
            s_arr_full[i].u_refs = 1;
            i_held += (process_fd_add(i_full, &s_arr_full[i], 0, false) == i);
        }
        int i_tables_before = s_i_tables;
        process_exited(i_full, 0, 0);
        process_fds_release(i_full);
        CHECK(i_held == 128 && i_tables_before == 2 && s_i_tables == 1
              && s_arr_full[127].u_refs == 0,
              "a table closed in whole batches is freed all the same");
        process_collect(i_full, NULL);

        process_exited(fp, 0, 0);
        process_fds_release(fp);
        CHECK(process_fd_count(fp) == 0 && files[0].u_refs == 0
              && s_arr_spare[0].u_refs == 0 && s_arr_spare[195].u_refs == 0
              && s_i_tables == 0,
              "a process that ends lets go of everything it held");
        process_collect(fp, NULL);

        CHECK(process_fd_add(9999, &files[3], 0, false) < 0,
              "no process, no descriptor");
    }

    /*
     * a process's threads: each a tid of its own out of the pids' count,
     * the process ending with the last of them, and the status it ends
     * with its first thread's, or its group exit's when it had one
     */
    {
        int i_proc = process_create("threads", 0, 0, false, 0);
        int i_two = process_add_thread(i_proc);
        int i_three = process_add_thread(i_two);
        CHECK(i_two > i_proc && i_three > i_two
              && process_pid_of(i_two) == i_proc
              && process_pid_of(i_three) == i_proc
              && process_find(i_two) == NULL
              && process_thread_count(i_proc) == 3,
              "a process's threads are numbered past its pid, and no tid "
              "is a pid");
        process_thread_signals(i_proc)->u_blocked = SIGNAL_BIT(SIGUSR1);
        int i_four = process_add_thread(i_proc);
        CHECK(process_thread_signals(i_four)->u_blocked
              == SIGNAL_BIT(SIGUSR1),
              "a new thread has its maker's mask");
        process_signal(i_proc, SIGUSR1);
        CHECK(!process_interrupt_pending(i_proc)
              && (process_interrupt_pending(i_two)
                  || process_interrupt_pending(i_three)),
              "and one sent to the process goes to a thread not blocking "
              "it");
        process_thread_signals(i_proc)->u_blocked = 0;
        CHECK(!process_thread_ended(i_proc, W_EXITCODE(4, 0), 10)
              && !process_find(i_proc)->exited
              && process_thread_count(i_proc) == 3,
              "the first thread ending is not the process ending");
        CHECK(process_doom_others(i_two, 0, true)
              && process_doomed(i_three) && process_doomed(i_four)
              && !process_doomed(i_two) && process_interrupt_pending(i_four),
              "a thread running a program dooms the rest, waking each");
        CHECK(!process_doom_others(i_three, 9, false)
              && !process_find(i_proc)->b_group_exit
              && process_add_thread(i_three) == 0,
              "and a doomed thread may neither doom another nor make one");
        process_thread_ended(i_three, PROCESS_KILLED, 20);
        process_thread_ended(i_four, PROCESS_KILLED, 20);
        process_lead(i_two);
        CHECK(process_thread_count(i_proc) == 1 && process_pid_of(i_proc)
              == i_proc && process_pid_of(i_two) == 0,
              "and alone, it is the first thread, the pid its tid");
        int i_five = process_add_thread(i_proc);
        CHECK(process_doom_others(i_five, W_EXITCODE(6, 0), false)
              && process_doomed(i_proc) && !process_doomed(i_five),
              "an exit of the whole process dooms the rest too");
        CHECK(!process_thread_ended(i_five, W_EXITCODE(1, 0), 30)
              && process_thread_ended(i_proc, PROCESS_KILLED, 40),
              "and the process ends with the last of them");
        CHECK(process_find(i_proc)->exited
              && process_find(i_proc)->i_wait_status == W_EXITCODE(6, 0),
              "with the group's code, whoever went last and however");
        process_collect(i_proc, NULL);

        int i_lone = process_create("lone", 0, 0, false, 0);
        int i_other = process_add_thread(i_lone);
        process_thread_ended(i_lone, W_EXITCODE(8, 0), 50);
        CHECK(process_thread_ended(i_other, W_EXITCODE(2, 0), 60)
              && process_find(i_lone)->i_wait_status == W_EXITCODE(8, 0),
              "with no group exit, the first thread's code is the one");
        process_collect(i_lone, NULL);
    }

    /*
     * a deadline rather than a countdown: a countdown must be
     * decremented by somebody on a schedule, and every tick touching
     * every process is a cost the machine pays whether or not anybody
     * set one
     */
    {
        int who = process_create("sleeper", 0, 0, false, 0);
        CHECK(who > 0, "a process to wake");

        uint64_t u_left = 99;
        uint64_t u_every = 99;
        process_set_timer(who, 5000, 0, 1000, &u_left, &u_every);
        CHECK(u_left == 0 && u_every == 0,
              "setting a timer reports nothing left on the last one");

        timer_run(3000);
        CHECK(!process_interrupt_pending(who), "and it does not fire early");

        process_set_timer(who, 10000, 0, 3000, &u_left, NULL);
        CHECK(u_left == 3000,
              "resetting it says how long the old one had left, which is "
              "what a program restoring an alarm it displaced needs to "
              "know");

        timer_run(12000);
        CHECK(!process_interrupt_pending(who),
              "the replaced deadline is the one that counts");

        timer_run(13000);
        CHECK(process_interrupt_pending(who),
              "and the new one fires when it is due");

        (void)process_take_interrupt(who);
        process_signal_state(who)->shared.u_pending = 0;
        timer_run(20000);
        CHECK(!process_interrupt_pending(who),
              "one set once fires once and then is gone");

        process_set_timer(who, 100, 0, 20000, NULL, NULL);
        process_get_timer(who, 20100, &u_left, &u_every);
        CHECK(u_left > 0, "one due and not gone off yet has a moment left, "
                          "and does not read as off");
        process_set_timer(who, 0, 0, 20100, NULL, NULL);

        /*
         * one that repeats goes off again once its signal is taken, on
         * its beat from when it was due: until then it is one signal
         * pending, not a timer going off over and over
         */
        struct signal_origin origin;
        process_set_timer(who, 1000, 500, 20000, NULL, NULL);
        timer_run(21000);
        CHECK(process_interrupt_pending(who),
              "one with an interval goes off when it is due");
        timer_run(23000);
        process_get_timer(who, 23000, &u_left, &u_every);
        CHECK(!timer_read(&process_find(who)->alarm).b_on && u_left == 0
              && u_every == 500,
              "and is not set again while its signal is not taken");
        s_u_now = 23260;
        CHECK(process_take_from(who, SIGNAL_BIT(SIGALRM), &origin) == SIGALRM
              && timer_read(&process_find(who)->alarm).u_due == 23500,
              "taken, it is set again for its next time on its beat");
        timer_run(23499);
        CHECK(!process_interrupt_pending(who), "and not before that");
        timer_run(23500);
        CHECK(process_interrupt_pending(who), "and goes off then");
        s_u_now = 23510;
        process_take_from(who, SIGNAL_BIT(SIGALRM), &origin);

        process_set_timer(who, 0, 0, 23600, &u_left, &u_every);
        CHECK(u_left == 400 && u_every == 500, "zero cancels, saying what was");
        timer_run(30000);
        CHECK(!process_interrupt_pending(who), "and nothing fires after");

        /*
         * an ended process's slot is the next process's, so its alarm
         * has to be gone before anybody can collect it
         */
        process_set_timer(who, 1000, 1000, 30000, NULL, NULL);
        process_exited(who, 0, 30500);
        bool b_gone = !timer_read(&process_find(who)->alarm).b_on;
        CHECK(b_gone, "a process that ends takes its alarm with it");

        /*
         * and no further if it did not: a slot made anew under a timer
         * still on leaves the list going round in circles
         */
        if (b_gone) {
            process_collect(who, NULL);
            int i_next = process_create("next", 0, 0, false, 31000);
            timer_run(40000);
            CHECK(!process_interrupt_pending(i_next),
                  "and the process its slot goes to next is not woken by "
                  "it");
        }
    }

    /*
     * an orphaned group: none of it has a parent in another group of its
     * session, so nobody is left who could put it in front or continue it
     */
    {
        int i_lead = process_create("lead", 0, 0, false, 0);
        int i_mid = process_create("mid", i_lead, 0, false, 0);
        process_inherit(i_mid, i_lead);
        int i_job = process_create("job", i_mid, 0, false, 0);
        int i_idle = process_create("idle", i_mid, 0, false, 0);
        process_inherit(i_job, i_mid);
        process_inherit(i_idle, i_mid);
        process_set_pgid(i_job, i_job);
        process_set_pgid(i_idle, i_idle);
        process_set_thread(i_job, 91);
        set_handler(process_signal_state(i_job), SIGHUP, 0x1000);
        set_handler(process_signal_state(i_idle), SIGHUP, 0x1000);
        process_signal(i_job, SIGTSTP);
        CHECK(!process_group_orphaned(i_job) && s_i_stopped_id == 91
              && s_b_stopped,
              "a job whose parent is in another group of its session is "
              "not orphaned, and a terminal's stop stops it");

        process_exited(i_mid, 0, 0);
        struct signal_state *p_jsig = process_signal_state(i_job);
        CHECK(process_group_orphaned(i_job) && !s_b_stopped
              && (p_jsig->shared.u_pending & SIGNAL_BIT(SIGHUP)),
              "its parent gone, init has it, which is in no group of its "
              "session: it is orphaned, and stopped, is sent SIGHUP and "
              "continued to hear it");
        CHECK(!(process_signal_state(i_idle)->shared.u_pending
                & SIGNAL_BIT(SIGHUP)),
              "and one orphaned with nothing stopped is told nothing");

        s_i_stopped_id = 0;
        process_signal(i_job, SIGTSTP);
        CHECK(s_i_stopped_id == 0
              && !(p_jsig->shared.u_pending & SIGNAL_BIT(SIGTSTP)),
              "a terminal's stop does nothing to an orphaned group");
        process_signal(i_job, SIGSTOP);
        CHECK(s_i_stopped_id == 91 && s_b_stopped,
              "but SIGSTOP stops anything");
        process_signal(i_job, SIGCONT);

        s_i_ended_sid = 0;
        process_fds_release(i_job);
        CHECK(s_i_ended_sid == 0, "a process that leads no session ending "
              "ends no session");
        process_exited(i_lead, 0, 0);
        process_fds_release(i_lead);
        CHECK(s_i_ended_sid == i_lead, "and its leader's ending does");
        process_exited(i_job, 0, 0);
        process_exited(i_idle, 0, 0);
        process_collect(i_mid, NULL);
        process_collect(i_job, NULL);
        process_collect(i_idle, NULL);
        process_collect(i_lead, NULL);
    }

    /*
     * the time a process's ended threads ran, each told as it went, and
     * what its collected children ran, theirs included
     */
    {
        int i_mom = process_create("mom", 0, 0, false, 0);
        int i_kid = process_create("kid", i_mom, 0, false, 0);
        int i_tid = process_add_thread(i_kid);
        int i_grandkid = process_create("grandkid", i_kid, 0, false, 0);

        struct cpu_usage ended = { 3, 1, 5, 2 };
        struct cpu_usage children;
        process_account(i_kid, &ended);
        process_account(i_kid, &ended);
        struct cpu_usage used = process_ended_usage(i_kid, &children);
        CHECK(used.u_user == 6 && used.u_system == 2 && used.u_waited == 10
              && used.u_preempted == 4
              && children.u_user == 0 && children.u_system == 0,
              "a process's ended threads' time adds up, each kind apart");

        struct cpu_usage little = { 1, 1, 1, 1 };
        process_account(i_grandkid, &little);
        process_exited(i_grandkid, 0, 0);
        process_collect(i_grandkid, NULL);
        process_thread_ended(i_tid, 0, 0);
        process_thread_ended(i_kid, 0, 0);
        process_collect(i_kid, NULL);
        used = process_ended_usage(i_mom, &children);
        CHECK(used.u_user == 0 && children.u_user == 7
              && children.u_system == 3 && children.u_waited == 11
              && children.u_preempted == 5,
              "once collected, its parent's children's, with its own");
        used = process_ended_usage(i_kid, &children);
        CHECK(used.u_user == 0 && children.u_user == 0,
              "a pid nobody has has run for nothing");
        process_exited(i_mom, 0, 0);
        process_collect(i_mom, NULL);
    }

    if (!failures) printf("all good\n");
    return failures;
}
