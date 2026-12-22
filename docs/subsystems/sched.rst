scheduling and processes
========================

``sched/`` is threads, the run queue, the context switch,
processes, signals, the lock discipline and init.

threads
-------

a ``struct thread`` is small on purpose: the saved stack pointer, and
everything else about a parked thread lives *on that stack*. one word is
the whole handle. (it was called ``rsp`` until 0.2.21. the x86 name for
it, in portable code. what it is, is a stack pointer.)

the state is one of ``READY``, ``RUNNING``, ``SLEEPING``, ``BLOCKED``,
``DEAD``. there is a fifth thing that is deliberately **not** a state:
``stopped``. a thread suspended by ctrl+z may *also* be blocked on a pipe,
or asleep, or ready. "what is it waiting for" and "may it run at all" are
different questions, and squeezing both into one enum means a
stopped-then-woken thread forgets it was stopped, which is a program that
resumes itself the moment anybody types at it.

``cpu`` is what a thread has had of the cpus: the timer ticks it was
running for, told apart by where each found it, in ring 3 or in the kernel
on its behalf, which are its user time and its system time, and how often
it left a cpu, to wait for something or because the cpu was taken from it.
the ticks are a *sampling* measure rather than a real accounting. a thread
that always yields just before the tick looks free, but it is honest about
being one, it is how every unix has told user time from system time, and it
is what turns the scheduler from a claim into something you can watch
(``top``). a thread that ends hands what it had to its process under the
scheduler's lock, the lock a reader adds the live threads' and the ended
ones' up under, so ``getrusage``, ``times``, ``wait4`` and the cpu clocks
count each tick once, and a process's never goes down.

a thread carries the console it belongs to and the pid of the program it is
running, if any. ``thread_create()`` builds one ready to go;
``thread_create_parked()`` builds one already blocked, so no other core can
grab it before its own core has claimed it.

the scheduler
-------------

round robin, preemptive, no priorities and no fairness accounting. it takes
turns. ``sched_init()`` adopts whatever is currently executing as thread 0
and spawns the idle thread, so after it ``kmain`` *is* a thread.

smp
~~~

``sched.h`` has the per-core entry points. ``sched_join()`` on a core
that has its own descriptor tables, ``sched_thread_cpu()``,
``sched_cores_scheduling()``, ``sched_cpu_running()`` for ``cpus``. a
thread marked ``RUNNING`` is on somebody's cpu and no other core may pick it
up: two cores running the same thread is two cores on one stack, which ends
exactly as badly as it sounds. the other cores are woken by
``arch/x86_64/trampoline.asm`` in real mode; see `the x86 parts
<arch.rst>`_.

an idle core halts until an interrupt comes, and looks for work after
every one: the run queue under the lock with interrupts off, and when
nothing wants the core, the halt with interrupts coming back on in one
go (``cpu_idle_irq_on()``), so a thread made ready after the look, which
an interrupt made ready, ends the halt. a thread made ready is offered
to an idle core, which another core kicks out of its halt to look again
(``cpu_kick()``). until 0.4.12 an idle core looked only when its quantum
ran out, up to 50 ms after the thread was woken.

the context switch
~~~~~~~~~~~~~~~~~~

``arch/x86_64/switch.asm`` saves six callee-saved registers and a return
address, and that is the entire parked state of a thread; everything else
the sysv abi already lets a function call clobber. rflags is deliberately
*not* saved, because every way of resuming a thread restores it some other
way: preempted threads come back through the ``iretq`` at the end of their
interrupt, threads that yielded come back through ``irq_restore()``, and
brand new threads ``sti`` for themselves in the bootstrap. that last one is
not optional. a new thread arrives via ``ret`` with interrupts still off,
and forgetting it silently kills preemption for the whole system.

the timer irq sends its EOI *before* running the handler, which looks
backwards. it is because the scheduler can switch threads inside the timer
handler and never return on that stack, and a freshly created thread has no
half-finished interrupt frame to return through, so the EOI would otherwise
never be sent and the pic would go quiet forever.

wait queues
-----------

a thread that needs to wait for something other than the clock parks on a
``struct waitq``. the keyboard has one, which is how a program sits at a
prompt costing zero cpu until you press a key.

a queue is a list of **entries**, not of threads, and a thread waits on as
many queues as it has entries on: a wait for a pipe, a terminal and a
socket at once is one thread on three queues, woken by whichever moves
first. an entry is the waiter's own memory, on its stack, or in the
thread itself for the one queue most waits are on (``own_entry``), and a
thread chains its entries, so the end of its wait, or its death, takes it
off every queue it is on.

a wait is ``wait_add()`` on each queue, ``wait_timeout()`` for a time
limit, ``wait_sleep()`` and ``wait_end()``, in that order, and
``waitq_enqueue()``, ``waitq_sleep()`` and ``waitq_block()`` are the one
queue case of it. a caller holding a lock of its own goes on its queues,
lets go of the lock, and then sleeps. a **lock must never be held across
the sleep**. turning interrupts off is a property of a thread and rides
through a context switch harmlessly, but a lock is a property of the
machine, and a sleeping thread holding one is a machine where nobody else
can ever have it.

the subtle part is the gap that leaves: what the caller looked for under
its lock and did not find can come between letting go and the sleep. so a
wake is kept. from the first queue or time limit of a wait to its end,
``b_waiting``, waking the thread sets ``b_woken`` whether it is asleep or
not, and a sleep that finds it set does not happen. a key put on the
queue in the gap ends the sleep before it begins rather than being lost,
and the reader does not wait for something that already happened. a
thread in no wait keeps nothing, so a wake that came before its wait
began, its start from parked among them, never cuts that wait short.

a wait that may have no queue and no time limit, which only a signal
ends, is begun by hand with ``wait_begin()``, before the caller looks for
a signal: begun only by the sleep, a signal raised between that look and
the sleep would wake a thread in no wait, which keeps nothing, and the
sleep would never end. a poll asked about no descriptors at all, and
with no time limit, is that wait.

every wait is made in that order: on its queues, a look, for what it
waits for and for a signal, then the sleep, then the end. whatever comes
after the look wakes the wait, so the sleep does not happen, and
whatever came before it is seen. a caller that looked first and went on
its queue after lost what came in between, a signal above all, until
something else woke it.

a process has a queue of its own, ``process_news()``, kept beside the
process table rather than in it, since a slot is cleared whole when it
is used again. its threads wait on it for news: ``wait4`` for a child
that ended, stopped or was continued, a vfork's parent for its child to
be done with the program they share, and an exec for the process's other
threads to end. whatever changes one of those wakes it, whether or not a
signal is sent for it: a stop the parent asked not to hear of is still
one ``wait4`` reports, and a SIGCHLD left to its default is dropped as
it is raised.

and a second, ``process_raised()``, beside it the same way, woken by
every signal raised at the process or at one of its threads, blocked,
ignored or not. a thread blocked in a call is woken by a signal it may
take, and a signalfd's reader waits for the ones it has blocked, which
wake no thread: this is how it hears of them.

timers
------

something to be done at a time is a ``struct ktimer``: when, in ms since
boot, and what to do. every timer that is on is on one list, soonest
first, so the tick looks at the head and stops at the first that is not
due however many there are, and the first core, the one that keeps the
time, runs the list as it moves the clock. a wait's time limit is a timer, one in each thread, and a sleep is
a wait on no queue with a time limit. until 0.4.12 every core's tick
walked every thread for the sleepers whose time had come.

an expiry runs under the list's lock, and that is what makes
``timer_stop()`` mean the timer is not going off either: whatever it was
doing is done by the time the call returns, and its memory is its
owner's again. a thread's timer is stopped as its wait ends, and before
the thread is freed. the price is what an expiry may do: wake threads and
raise signals, whose locks rank above the timers', and never set or stop
a timer.

a timer goes off once. one that repeats is set again by its owner, for
the first of its times after now counted from when it was last due, as
what it raised is taken: a program's alarm whose signal nobody takes is
not going off again and again meanwhile.

locks
-----

``spinlock.c`` exists because this kernel spent twelve versions using
``cli`` as mutual exclusion. that worked, and for a real reason: with one
core the only thing that could interrupt a critical section was an
interrupt. the question changed in 0.2.0. turning interrupts off on
*this* core says nothing about a thread on *that* one, and every one of
those thirty-nine places was quietly reclassified from correct to wrong by a
version that did not touch any of them.

so there is a real lock, and both halves of the problem at once:
``spin_lock_irq`` protects against this core's interrupts *and* the other
cores, and hands back the flags, so it drops into exactly the shape
``irq_save``/``irq_restore`` already had. that was deliberate. an audit of
thirty-nine call sites is worth doing where every change looks the same and
any that does not stands out.

ranks
~~~~~

two locks taken in opposite orders by two cores is a machine that stops,
with no fault and nothing printed. the only defence is a **rank** every
lock declares and never violates: a lock may only be taken while holding
locks of *lower* rank. it is checked, not hoped for.

::

    LOCK_RANK_FIFO      the fifos open, held to find or make one's pipe
    LOCK_RANK_PIPE      a pipe wakes threads and calls nothing below it
    LOCK_RANK_FUTEX     a futex's waiters, which read the word they wait on
    LOCK_RANK_MOUNT     the mount table, held to look a name up
    LOCK_RANK_TTY       a terminal, which takes keys out of input
    LOCK_RANK_MM        a program's memory, which a fault takes
    LOCK_RANK_SHARED    pages spaces share, and a file's bytes under them
    LOCK_RANK_DEVICE    input, pci, the disk
    LOCK_RANK_CLOCK     the cmos clock, a leaf: anything may ask it
    LOCK_RANK_ALARM     what each process's alarm is set to
    LOCK_RANK_TIMER     the timers, whose expiries wake and signal under it
    LOCK_RANK_SCHED     the run queue
    LOCK_RANK_PROCESS   the process table, which sched reaches into
    LOCK_RANK_HEAP      slab, and kmalloc above it
    LOCK_RANK_PMM       which the heap calls into, never the reverse
    LOCK_RANK_PRINT     anything may print; printing takes nothing

the clock got a rank of its own in 0.2.21, and the story is worth keeping:
the rule caught it the first time a filesystem stamped a file it had just
created. the disk lock is held for a whole create, and putting a timestamp
on the new inode means reading the clock, which was the same rank. a rank of
its own rather than reordering anything, because the clock is a leaf.

the terminal got one in 0.4.7 for the opposite reason. a key is taken out
of input and put through the terminal's discipline under one hold of the
terminal's lock, so that two readers draining one terminal at once cannot
swap two keys, and that means holding the terminal's lock while taking
input's, which was the same rank.

an address space got one in 0.4.8, when a process's threads came to
share one. a fault takes its lock wherever the kernel reaches into ring
3, so it sits below everything a copy to or from a program may be made
under, and it takes nothing itself but the memory under it.

processes
---------

a process is a program someone started, and it **outlives the threads that
ran it**. that outliving is the entire point: a thread is reaped the moment
it dies, so if the exit code lived on a thread there would be nothing left
to read it from by the time a parent asked. so the code, the name and the
parentage live in a process slot that stays occupied until somebody collects
it. that is a zombie.

``struct process`` carries the pid, the parent, the **job group** (``pgid``)
and the session, the uid, the current working directory, the file
descriptors, the limits, and the signal state. the environment is not
the kernel's: exec copies it onto the new program's stack, and from
there it is the program's to keep.

pid 0 is not a process at all; it is the parent of what the kernel starts
itself, which is ``/init``. pid 1 is init, handed out first so reparenting
has a number that is known before the process it names exists.

threads
~~~~~~~

a process has threads, as many as a program makes with ``clone``, and
they are all of it at once: one address space, one table of descriptors,
one working directory and root, one set of signal actions, one group and
session. what a thread has of its own is what it runs with: its
registers and its stack, its tid, its signal mask and the signals sent to
it alone, its alternate stack, the word its end clears. the table keeps
that in a ``struct task`` beside each process, and a process's first
thread has the process's pid for its tid; every other tid is numbered
out of the same count, so a tid is never somebody else's pid, and
``kill`` given one means its process.

``clone`` makes a thread with the flags a thread library passes, all of
the sharing at once, ``CLONE_VM``, ``CLONE_FS``, ``CLONE_FILES`` and
``CLONE_SIGHAND``, with ``CLONE_THREAD``. the new thread holds a use of
the space, starts on the stack it was given with the tls it was given,
and has its maker's mask. a process may share one thing with its
parent, its memory, with ``CLONE_VM``: posix_spawn's child, which runs
in its parent's memory with the parent waiting, ``CLONE_VFORK``, until
it runs its program and has a space of its own. a process that shares
anything else of another's is neither a thread nor a process here, and
is ``-EINVAL``.

a thread ends with ``exit``, and its process with its last thread. the
status a process ends with is its first thread's, unless the process
was ended as a whole: by ``exit_group``, which every libc's ``exit``
is, or by a signal whose default is to end it, from whichever thread
takes it. either dooms every other thread of the process, waking it,
continuing it when it is stopped, and ending it on its way back to ring
3, and the process ends with that code once the last of them has. its
descriptors are closed then, and not before.

``exec`` from any thread dooms the others and waits for them to be
gone, and the thread that called it is the process's only one after,
its tid the pid. a fork from any thread makes a process of one thread,
a copy of the one that forked. and a stop is the whole process's: every
thread stops, and every thread is continued.

the process table (``process.c``) is where ``ps``, ``wait``, ``kill`` and
reparenting all bottom out. children are reparented to init as their parent
goes, inside ``process_exited()``, since the moment the parent ends is the
only moment anybody could notice, and a child born to a parent that has
already ended, or is not there at all, is init's from birth. so every
orphan has init for its parent, and init finds them all with ``wait``.

file descriptors
~~~~~~~~~~~~~~~~

0, 1 and 2 were not descriptors until 0.2.9. the syscall layer answered
them directly. that held until `echo hi > file.txt`, which is stdout
pointing at a *file*, and there was nowhere to write that down. so they are
real slots now, filled in when the process is made.

every read and every write is one lookup and a switch, and **redirection is
just a different thing in the slot before the program starts**: a program
that cannot tell where its output goes is a program that works in a
pipeline, in a file, and on a screen without knowing which. see `pipes and
redirection <fs.rst>`_.

jobs
~~~~

``cat x | grep y | wc -l`` is three processes and *one* thing the person
typing it is thinking about. ctrl+z has to stop all three or none, ctrl+c
has to reach all three, and ``fg`` has to bring all three back, so they
share a job group, and that number is the pid of the first of them. a
command on its own is a group of one.

signals
-------

until 0.3.7 there was one flag called ``interrupted``, and it was as close
to a signal as this kernel got. that is enough for ``cat`` and not enough
for anything that runs for a minute.

signals are numbered the way every x86_64 program numbers them: 1 to 31
with their usual meanings, SIGINT 2, SIGTERM 15, SIGCHLD 17 and the rest,
and 32 to 64 left for a program to give a meaning to. a set of them holds
signal n at bit n - 1 of a 64 bit word, which is a sigset_t's layout.

a signal in this kernel is **a bit in a word**, not a message: there is no
queue and no payload, and raising one that is already raised changes
nothing. two ctrl+c presses in the same instant are one interrupt, which is
exactly right and is the first thing people expect to be wrong. that also
means signals cannot be counted, and any design that wants to count them
wants something else.

a process ignores a signal, takes the default action, or runs a handler.
the default is nearly always "die", and the exceptions are the interesting
ones. SIGCHLD arrives constantly and a default of death would mean every
shell exiting the moment a command finished; SIGWINCH and SIGURG are news,
and are ignored too. SIGTSTP, SIGTTIN and SIGTTOU stop, and SIGCONT
continues. SIGKILL and SIGSTOP may not be
caught, blocked or ignored, which is the entire reason the system can still
be saved by somebody who can type.

the hard part is not delivery. every blocking call here was written
assuming it finishes for one of two reasons: what it waited for happened, or
the thing it waited on went away. a signal is a third, and a call that does
not know about it either sleeps through the interrupt or, worse, returns
as though it succeeded. so a blocked thread carrying a deliverable signal is
*woken*, and the call returns "interrupted" rather than a result. that
distinction has to reach the program, because a read that returns 0 on an
interrupt is indistinguishable from end of file.

the state is in two halves. a process's, ``struct signal_state``, is what
each signal does, which every thread of the process shares, and the set
raised at the process as a whole, by ``kill`` or a child ending, for
whichever of its threads takes one first. a thread's, ``struct
signal_thread``, is what that thread has blocked, the set raised at it
alone, by a fault it made or a ``tkill``, and where its handlers run. a
thread takes its own before its process's: a fault has to be the next
thing it hears of, since the instruction that made it is the next thing
it would run. a handler runs with its own signal blocked, so a SIGINT
inside the SIGINT handler waits rather than nesting, without it, ctrl+c
held down is a stack that grows until it hits the guard page. see
`sigsuspend` and the rest in `the system calls <../syscalls.rst>`_.

one raised at a process is for one of its threads, not all of them: the
first thread when it does not block it, and otherwise the first that does
not, and that thread is the one woken. the process has a signal blocked
when every one of its threads blocks it, which is when it waits, pending,
for whichever unblocks it first, and when an ignored one is not simply
gone as it is sent.

signals are delivered on every way back to ring 3, from a call, an
interrupt or a fault, since each leaves the same frame and the kernel has
the program's registers to hand in all three. a program busy in a loop
makes no calls, and the timer's next tick delivers to it all the same,
handler included. SIGKILL ending anything at all is the whole of its
promise.

a fault in ring 3 is raised as a signal against the program that made
it: SIGSEGV for memory, SIGILL for an instruction the cpu will not run,
SIGFPE for arithmetic, SIGTRAP for a breakpoint and SIGBUS for an
unaligned access the program asked to hear about. a handler may catch
it, and nothing may ignore or block it: one that is goes back to its
default first, since returning to the instruction that faulted would
fault again forever. the log says which program, which fault and where.

stopping and continuing are acted on when the signal is sent rather than
delivered. a stopped thread never runs to come back from a call, so a
SIGCONT left pending for it would wait forever, and a loop makes no calls
to stop at. a stop that is caught, ignored or blocked is the exception,
and waits for delivery like any other. the process remembers which signal
stopped it, and ``wait`` with ``WUNTRACED`` tells a parent, once per
stop, which is how a shell learns that ctrl+z happened to its job.

a group is **orphaned** when none of its members has a parent in another
group of the same session: nobody is left with job control over it,
nobody who could put it in front or continue it. a session leader's own
group always is, its parent being in another session. so a process
ending looks at the groups its end may orphan, its own when its parent
was in another group of the session and each of its children's, and one
orphaned now with a member stopped is sent ``SIGHUP`` and then
``SIGCONT``, or it would stay stopped for ever. ``SIGTSTP``, ``SIGTTIN``
and ``SIGTTOU`` do nothing to a member of an orphaned group, at sending
or at delivery; ``SIGSTOP`` stops anything.

a program sends one with ``kill``, or with ``tkill`` and ``tgkill``,
which raise it at one thread, and only where it has a say: to a process
of its own uid, ``SIGCONT`` to any process of its session, or to
anybody's when it is root. the kernel raises signals
of its own, ctrl+c and a pipe with no reader among them, and those go
wherever they are due; the rule is about one program reaching another.
a guest able to stop root's programs, init among them, would be a guest
able to stop the machine.

futexes
~~~~~~~

a lock in ring 3 is a word in the program's memory, which the program's
own atomic instructions take and give back, and a futex is the call for
when the word says somebody has to wait. a mutex nobody else wants never
makes a call at all. so the kernel keeps no futexes, only the waiting:
each waiter on its own stack for as long as it waits, filed under the
word. a word in memory mapped shared is named by its set of shared pages
and its place in the set, which is the same in every process mapping
it, wherever each has it, so a wake in one reaches a waiter in another.
any other word is named by the address space it is in and its address,
and the same address in two spaces is two words. ``FUTEX_PRIVATE_FLAG``
says a word is the process's own, and names it by its space whatever
memory it is in, so its wakes stay in the process.

the one thing a futex has to get right is a wake that comes between a
waiter reading the word and going to sleep. a waiter holds the futex lock
from reading the word to being filed under it, and a waker takes it
after changing the word, so the wake finds the waiter filed, or the
waiter finds the word changed and does not wait. a waiter is woken by a
wake, by its time limit, by a signal, or for nothing at all, which every
caller of a futex allows. a thread's end clears the word
``set_tid_address`` or ``CLONE_CHILD_CLEARTID`` named and wakes one
waiter on it, which is how a thread is joined.

a robust mutex is one whose holder may end holding it, and a libc keeps
the ones a thread holds on a list in the thread's memory, which
``set_robust_list`` names. however a thread ends, by its own exit, its
process's, a signal or another thread's exec, and when it runs another
program, the kernel walks the list in the thread's own memory: each
mutex whose word still names the thread is marked as its owner gone,
``FUTEX_OWNER_DIED``, keeping its waiters' bit, and one waiter is woken
to take it and be told. a word is changed with one locked compare and
swap on the program's memory, since another process may be taking its
waiters' bit at the same moment. a list that does not end is followed
for ``ROBUST_LIST_LIMIT`` entries.

a job is a process group, and a shell makes one with ``setpgid``: itself
or a child of its own, into a group named after it or one that already
has a member of the same user. minus a pgid, given to ``kill``, is the
whole group, and reaches every member the sender may signal; 0 is the
sender's own group, and -1 everybody it may signal but init and itself.
signal 0 sends nothing, and says whether it could have.

init
----

until 0.2.19 ``kmain`` started the shells itself. that works exactly once,
and gives the machine no answer to what order things come up in, what
happens when one dies, who owns an orphan, or what "shut down" means.

so there is a process 1, and it is the medium's: the program ``/init``. a
kernel is not a system. which consoles get a login, what a session is, what
happens when one ends and who collects an orphan are the system's to
decide, and every orphan is handed to ``/init``. a medium with no ``/init``
is refused at boot, with a panic that says why, rather than given a login
the kernel made up.

the kernel keeps its own half in a thread named ``services``. it brings the
kernel's services up in an order: the flusher, then the network. it restarts what dies, stops restarting what dies too
often, and takes the machine down **in the reverse of the order it came
up**. that last one is not ceremony: the disk has had a write-back cache
since 0.2.13, so a machine that resets while anything can still write loses
whatever had not reached the drive. everything has to be *stopped* before
the sync, and it can only be stopped in an order if it was started in one.

``/init`` is made first, parked, so that it is pid 1, and let go only once
the flusher is up, in front of console 0 so that what it says before it
takes a console of its own is seen. if it ever ends, the kernel panics:
nothing is left to start a session, take an orphan or bring the machine
down, and a machine that only looks alive is worse than one that says so.

a program asks for the road down with ``reboot``, root's alone, and it is
the only road down there is: every program but init first, then the
services in the reverse of their order, then the disk written out and its
journal closed. init is left waiting in the call, which is where an
init that asked is meant to be.

a *service* is a kernel thread the ``services`` thread is prepared to start
again: the flusher and the network. everything else is a program, and a
program is ``/init``'s to start again or not. the respawn
rule: ``INIT_RESPAWN_MAX`` (5) deaths inside ``INIT_RESPAWN_WINDOW_MS``
(10 s) and it gives up. the window matters as much as the count. five
deaths in a second is a loop, five across an afternoon is five separate
accidents.

the *policy* is split from the thread that acts on it (``init_table_*``,
``init_should_restart()``) for the same reason the mouse decoder is split
from the mouse: what is worth testing is the decisions, and a decision that
can only be reached by letting a real service die five times on a real
machine is a decision nobody ever checks.

users
-----

a user is a uid, and the kernel knows nothing else about one. names,
passwords and who may log in are the system's, kept wherever its login
looks for them. what the kernel holds to is what a uid can and cannot
reach, and that half is enforced by hardware: ring 3, an address space of
its own, and a kernel that checks a uid before handing anything over.

a login in ring 3 checks the password itself and then becomes the user
with ``setuid``. root may become anybody and anyone else only who they
already are, so the one way to a uid of 0 is to have it already, and a
login that has become a guest cannot come back.

ring 3
------

``usermode.c`` and ``arch/x86_64/{syscall,usermode}.asm`` are the way in and
out of ring 3. a call comes in by ``syscall``, an interrupt or a fault through
the idt, onto the stack the tss's ``rsp0`` names, and each leaves the same
frame, ``struct pt_regs``. every way back out is ``iretq`` from that frame, and
on the way, a pending signal is delivered, from a call, an interrupt or a
fault alike. the x87 and sse registers and the fs base are the program's
too, saved into the thread on every switch, copied by ``fork``, set to
what a new program expects by ``exec``, and set aside for a signal
handler, which starts with a fresh set. a fault in ring 3 is the
program's: it becomes its signal,
SIGSEGV, SIGILL, SIGFPE, SIGTRAP or SIGBUS, which a handler may catch and
which nothing may ignore or block, and by default the program dies of it. a program gets its own address space (see
`memory <mm.rst>`_), its own process slot, and a set of descriptors. the
syscall interface itself is documented in `the system calls
<../syscalls.rst>`_.

the process interface
---------------------

a process is a program someone started, and it outlives the threads that ran
it. it owns the descriptors, the working directory and the signal actions,
which is what makes ``&`` and ``cd`` mean anything: each of those belongs
to the process rather than to a thread or to the program.

what follows is what each call takes and gives back, and what each field of
the table means.

``#define FDS_FIRST       64``
    how many descriptors a process has room for in its own slot, which
    is as many as most ever open. ``FDS_SOFT`` (1024) and ``FDS_HARD``
    (4096) are the RLIMIT_NOFILE a process the kernel starts is given,
    and ``FDS_MOST`` (1048576) the most root may raise it to.

``#define PROCESS_KILLED  (-1)``
    what the kernel records when a process was killed rather than choosing to go

``struct fd_table fds;``
    what each descriptor is open on, NULL for one that is not, and a bit
    each for those that close when the process runs another program. the
    file is shared with whatever descriptors were duplicated or forked
    from this one. the table starts as ``arr_first_files`` and
    ``u_first_cloexec``, in the slot, and moves to one off the heap the
    next power of two past a descriptor wanted beyond its room, never past
    the limit. a forked child gets room for the highest its parent has
    open, and an ended process's table goes back to the slot's.

``int      pgid;``
    which job this belongs to.

``bool     announce;``
    whether to narrate this one's comings and goings.

``struct signal_state sig;``
    the process's half of its signals: what each does, and those raised
    at the process as a whole.

``uint64_t sig_trampoline;``
    where a handler returns to, in the program's own text.

``struct ktimer alarm;``
    ITIMER_REAL, which raises SIGALRM from the tick when it is due,
    whatever the process is doing, with ``u_alarm_due`` and
    ``u_alarm_every``, when it was last set to be due and how often it
    repeats. one that repeats is set again as its SIGALRM is taken, on
    its beat, and the alarm is stopped as the process ends, before its
    slot can be anybody else's.

``int      killed_by;``
    how it ended, when it ended by signal rather than by exiting.

``char cwd[PATH_MAX];``
    where this process is standing.

``/* where a process is standing, and moving it. */ const char *process_cwd(int pid);``
    claim a slot. returns the new pid, or 0 if the table is full

``const char *process_cwd(int pid);``
    where a process is standing, and moving it.

``bool process_announces(int pid);``
    should this one's arrival and departure be narrated?

``int  process_uid(int pid);``
    who a process runs as.

``int  process_pgid(int pid);``
    a job is a group, and everything the terminal does it does to a whole one: the keys belong to a group, ctrl+c reaches a group, ctrl+z stops a group

``struct task``
    a thread of a process: its tid, the process it is a thread of, the
    scheduler's thread running it, whether it has a signal to look at,
    the word its end clears, and its half of the signal state. a
    process's first thread has the process's pid for its tid.

``void process_set_thread(int i_tid, int i_thread);``
    note which of the scheduler's threads runs a thread, once there is one.

``int  process_thread(int i_tid);``
    which of the scheduler's threads runs it, or 0.

``int  process_add_thread(int i_from);``
    another thread for ``i_from``'s process, with its mask: the tid, or
    0 when there is no room or the process is on its way out.

``bool process_thread_ended(int i_tid, int i_code, uint64_t u_now_ms);``
    a thread has ended: true when it was its process's last, and the
    process has ended with it, with its group exit's code or else its
    first thread's.

``bool process_doom_others(int i_tid, int i_code, bool b_exec);``
    every other thread of the process ended on its way back to ring 3:
    for an exec, or for the whole process ending with ``i_code``. false
    when the caller was doomed first.

``void process_exited(int pid, int code, uint64_t now_ms);``
    it finished. the slot stays occupied, holding the code, until somebody collects it

``bool process_collect(int pid, int *code);``
    has it finished? if so, take the code and free the slot. what it had
    of the cpus, and what its own children had, become its parent's
    children's.

``uint64_t process_made(void);``
    every process and thread made since boot: ``processes`` in
    ``/proc/stat``.

``int process_last_id(void);``
    the pid or tid handed out last, which ``/proc/loadavg`` ends with.

``void process_account(int i_pid, const struct cpu_usage *p_used);``
    what an ended thread had of the cpus, added to its process's.

``struct cpu_usage process_ended_usage(i_pid, p_children);``
    the ended threads' part of a process's usage, and its children's.

``size_t process_interrupt_all(void);``
    raise the interrupt flag on everything still running, and say how many that was.

``const char *process_name(int pid);``
    what it is called. a forked child takes its parent's name, since it is the same program

``void process_inherit(int i_child, int i_from);``
    a forked child made a copy of the process thread ``i_from`` is in:
    the group and session, who it runs as, its umask and limits, the
    working directory, the signal actions, and that thread's mask and
    alternate stack. not what is pending: a child is not born owing its
    parent's interrupts. the environment is not here: it is in the
    program's own memory, which fork copies with the rest

``void process_interrupt(int pid);``
    deliver an interrupt.

``bool process_signal(int pid, int sig);``
    raising one is all any of this does from outside: what happens next is decided when the process next returns to ring 3, by the rules in signal.h. false if there is no such process or no such signal

``struct signal_state *process_signal_state(int pid);``
    the state itself, for the syscalls that install handlers and set masks.

``enum signal_action process_take_signal(int pid, int *sig_out, uint64_t *handler_out);``
    what to do about the signal now due, if any.

``void process_set_timer(i_pid, u_value_ms, u_every_ms, u_now_ms, ...);``
    ITIMER_REAL set, or stopped for a u_value_ms of 0, and what it was
    set to before: what ``alarm`` and ``setitimer`` do.

``void process_get_timer(i_pid, u_now_ms, p_left, p_every);``
    what it has left, never 0 for one that is on, and how often it
    repeats: ``getitimer``.

``bool process_interrupt_pending(int i_tid);``
    whether a thread has a signal to look at, which is what ends a call
    that would otherwise wait. asking does not consume it

``bool process_take_interrupt(int i_tid);``
    take it, clearing the flag. true if there was one

``int process_fd_add(int i_pid, struct file *p_file, int i_from, bool b_cloexec);``
    a file at the lowest descriptor free from i_from up, keeping the
    caller's reference: the descriptor, or -EMFILE.

``struct file *process_fd_file(int i_pid, int i_fd);``
    the file a descriptor is open on, with a reference to put, or NULL.

``bool process_fd_replace(int i_pid, int i_fd, struct file *p_file, bool b_cloexec, struct file **pp_old);``
    a file at a given descriptor, whatever was there handed back to be put.

``struct file *process_fd_take(int i_pid, int i_fd);``
    a descriptor closed: the file it was open on, to be put.

``bool process_fds_inherit(int pid, int from);``
    the child holds the parent's files, not copies of them.

``void process_fds_release(int i_pid);``
    every descriptor closed, as a process ends; every way a process ends
    calls it, with no lock held, since a pipe's end closing wakes threads.

``void process_fds_exec(int i_pid);``
    the descriptors marked close-on-exec closed.

``size_t process_fd_count(int pid);``
    how many a process is holding, for `ps` and tests

``const struct process *process_at(size_t index);``
    walk the table. index from 0; slots that are free are skipped


the signal interface
----------------------

what a program can be told without asking. a signal is a bit rather than a
message: there is no queue and no payload, so raising one that is already
raised changes nothing, and two ctrl+c presses in the same instant are one
interrupt. a process ignores it, takes the default action, or runs a handler,
and the two that may not be caught are what keeps a machine recoverable from
outside.

``#define SIG_DEFAULT 0``
    what a handler value of 0 or 1 means, matching every unix since the
    seventh edition.

``struct signal_set``
    the signals raised and not taken, ``u_pending``, one bit each, and
    who raised each one, ``arr_origin``.

``struct signal_state``
    a process's half: ``arr_action``, what each signal does for every
    thread of the process, and ``shared``, the set raised at the
    process as a whole.

``struct signal_thread``
    a thread's half: ``u_blocked``, its mask; ``own``, the set raised at
    it alone; ``altstack``; and the mask a ``sigsuspend`` replaced, kept
    for the handler that ends the wait to go back to.

``bool signal_raise(s, p_set, u_blocked, sig, origin)``
    raise one into a set, for a thread with ``u_blocked`` blocked. one
    that would be ignored and is not blocked is gone as it is raised,
    so it can cut no wait short.

``int signal_next(s, t)``
    which signal ``t`` takes next: its own lowest, then its process's
    lowest, of those it does not block. 0 for none.

``enum signal_action signal_action_for(s, sig)``
    what to do about ``sig``, given the process's actions.

``enum signal_action signal_take(s, t, sig, act, old_mask, origin)``
    take it off the thread's set, or its process's, and for a handler
    block what the action says to for the duration, handing back the
    mask the handler's frame puts back.

``bool signal_set_action(s, sig, act)``
    an action, refused for ``SIGKILL`` and ``SIGSTOP``. one ignored from
    now on is gone from the process's set; ``process_set_action`` takes
    it out of every thread's too.

``void signal_set_mask(t, mask)``
    a thread's mask, ``SIGKILL`` and ``SIGSTOP`` silently left out of it.

``bool signal_deliverable(s, t)``
    whether ``t`` has anything to take: the question the way back to
    ring 3 asks, and the one a blocking call asks to decide whether to
    give up.


the init interface
--------------------

process 1 and what it supervises. init brings the machine up in an order,
restarts the services that die, stops restarting the ones dying in a loop,
adopts what has been left behind, and takes the machine down again.

the table and the decisions about it are kept apart from the thread that acts
on them, so the decisions can be tested without a machine: a decision that
can only be reached by letting a real service die five times on real hardware
is a decision nobody ever checks.

``#define INIT_SERVICES_MAX  8``
    a service is a kernel thread init is prepared to start again.

``unsigned console;``
    which screen it belongs to.

``bool respawn;``
    should it be started again when it ends?

``enum init_action { INIT_LEAVE,         /* it was never meant to come back */ INIT_RESTART, INIT_GIVE_UP,       /* it is dying in a loop. stop feeding it */ };``
    what to do about a service that has just ended

``void init_table_reset(struct init_table *t);``
    split out from the thread that acts on it for the same reason the mouse decoder is split from the mouse: what is worth testing here is the *decisions*, and a decision that can only be reached by letting a real service die five times on a real machine is a decision nobody ever checks. these three take a table and a clock reading and touch nothing else.

``bool init_add(struct init_table *t, const char *name, void (*entry)(void *),``
    add one. false if the table is full

``void init_started(struct init_table *t, size_t i, int tid, uint64_t now_ms);``
    note that service `i` is now running as thread `tid`

``int init_find(const struct init_table *t, const char *name);``
    find one by name. -1 if there is no such service

``bool init_boot(void);``
    make process 1 and the thread that runs it.

``enum init_stop { INIT_REBOOT, INIT_POWEROFF, };``
    how the machine stops

``void init_stop_machine(enum init_stop how) __attribute__((noreturn));``
    ask init to take the machine down.


the sched interface
---------------------

what runs next. the scheduler is portable code right up to the three moments
where a processor has to be involved, and everything here is a ring of
threads, a quantum, and the rules for who gets the cpu when somebody becomes
ready, goes to sleep, or stops existing.

``void sched_init(void);``
    adopts whatever is currently executing as thread 0 and spawns the idle thread.

``void sched_yield(void);``
    give up the rest of the timeslice

``void sleep_ms(uint64_t ms);``
    block for a while. the cpu goes to somebody who can use it

``uint64_t sched_quantum_ms(void);``
    how long a thread gets before it is interrupted, in milliseconds.

``void sched_tick(bool b_user);``
    called from the timer irq, told whether it interrupted ring 3.
    charges the tick, counts down the quantum and preempts

``void sched_add(struct thread *t);``
    drop a freshly built thread into the run queue.

``struct waitq { struct wait_entry *p_head; };``
    a place for threads to wait for something that isnt a clock: the
    entries they wait on it by.

``void wait_begin(void);``
    a wait begun with no queue and no time limit yet: a wake from now on
    is kept.

``void wait_add(struct waitq *q, struct wait_entry *p_entry);``
    the caller on one more queue, by an entry that stays its own until its
    wait ends.

``void wait_timeout(uint64_t u_ms);``
    and woken u_ms from now if nothing it waits on is first.

``void wait_sleep(void);``
    asleep until something it waits on is woken, unless something was
    since the wait began, which was kept for this.

``void wait_end(void);``
    off every queue it was on, and the kept wake forgotten.

``void waitq_block(struct waitq *q);``
    park the running thread until somebody wakes this queue.

``void waitq_enqueue(struct waitq *q);``
    the same thing in two halves, for a caller holding a lock of its own,
    by the thread's own entry.

``bool sched_join(unsigned cpu, const char *idle_name);``
    a core other than the first, joining the scheduler.

``void sched_idle(void);``
    the idle loop, which a core that joined runs from then on, standing on
    the idle thread it joined with.

``size_t sched_cores_scheduling(void);``
    how many cores are actually taking work

``bool sched_cpu_stat(unsigned u_cpu, struct sched_cpu_stat *p_out);``
    what a core's ticks found it doing since it joined, a thread's work
    in ring 3, a thread's in the kernel, or idle, and how often it went
    from one thread to another: ``/proc/stat`` and ``/proc/uptime``.

``void sched_load(uint64_t arr_load[3]);``
    the load averaged over one minute, five and fifteen. every five
    seconds and a tick, the first core folds the threads that want a cpu,
    running or ready and not stopped, into each with ``lib/loadavg.c``,
    the tick more so the count does not keep landing on whatever happens
    every five seconds.

``size_t sched_runnable(size_t *p_threads);``
    how many threads want a cpu now, and how many there are.

``const char *sched_cpu_running(unsigned cpu);``
    the name of whatever a given core is running this instant, for `cpus`

``void waitq_wake_all(struct waitq *q);``
    wake everyone parked on the queue, and empty it. safe to call from an
    irq

``void sched_dump(void);``
    walk the run queue (for the `ps` command in m6)

``void sched_show_threads(void);``
    the run queue and any pipe still open, which is what ``/proc/threads``
    is

``void sched_proc_init(void);``
    registers ``/proc/threads``, for anyone.

``bool sched_info(int i_id, struct sched_info *p_out);``
    what the scheduler knows of one thread, for ``/proc``: its state,
    whether it is stopped, what it has had of the cpus, the core it ran
    on last and its name.

``struct addrspace *sched_space_of(int i_pid);``
    the space a process's threads run in, with a use of it the caller
    lets go of: what ``/proc/<pid>`` reads a program's arguments and
    regions out of. a thread lets go of its space only once it is out of
    the ring, so one found under the lock is safe to take a use of.

``struct addrspace *sched_swap_space(t, p_new);``
    exec's swap of the caller's space for the new program's, under the
    lock, so ``sched_space_of`` never finds a space the thread has let
    go of.

``void sched_show_stack(int i_id);``
    the kernel's call trace of a thread, which is ``/proc/<pid>/stack``:
    the caller's own, walked as a panic walks it with nothing on fire,
    or one parked, from the frame its switch left on its stack. one
    parked stays parked while the lock is held, since a core needs it to
    switch to one. one running on another core has a stack that changes
    as it is read, and prints nothing.

``bool sched_thread_alive(int id);``
    is there still a thread with this id that has not finished?

``struct cpu_usage sched_process_usage(i_pid, p_children);``
    what a process has had of the cpus, its live threads' and its ended
    ones', and what the children it collected had: what ``getrusage``,
    ``times``, ``wait4`` and the cpu clocks tell.

``void sched_account(struct thread *t);``
    an ending thread's usage handed to its process, under the lock a
    reader adds the two up under.

``enum sched_kill_result sched_kill(int id);``
    mark a thread dead so the reaper collects it.

``void sched_wake_thread(int id);``
    wake a thread's wait, whatever it waits on: runnable if it is asleep,
    and its sleep kept from happening if its wait has begun and it is not
    asleep yet. one parked is only made runnable.

``void sched_set_stopped(int id, bool stopped);``
    stop a thread, or let it go again.


the spinlock interface
------------------------

locks. turning interrupts off on this core says nothing about a thread on
*that* one, so a critical section that has to be safe from both takes a lock
and stops interrupts, which is what ``spin_lock_irq`` does in one call.

every lock declares a rank and may only be taken while holding locks of a
lower one. two locks taken in opposite orders by two cores is a machine that
stops with no fault and nothing printed, so the order is checked rather than
hoped for.

``LOCK_RANK_CLOCK, LOCK_RANK_SCHED,            /* the run queue */ LOCK_RANK_PROCESS,          /* the process table, which sched reaches into */ LOCK_RANK_HEAP,             /* slab, and kmalloc above it */ LOCK_RANK_PMM,              /* which the heap calls into, never the reverse */ LOCK_RANK_PRINT,            /* anything may print; printing takes nothing */``
    the clock, which is a device that other devices ask.

``volatile uint32_t owner;``
    which core has it, for saying something useful when it goes wrong.

``volatile uint64_t contended;``
    how often somebody had to wait.

``volatile uint32_t listed;``
    whether this one is in the registry of every lock.

``void spin_abandon_all(void);``
    once the machine is dying, locks are in the way rather than any use: a panic while holding one would take the print lock, find it already held by this very core, and panic about that instead. called first thing by panic()

``size_t spin_count(void);``
    how many locks are registered, for deciding what to split up later


the thread interface
----------------------

a thread: where the cpu left it, how much it has run, who it belongs to, and
whether it is runnable, waiting or gone. everything about a parked thread
lives on its own stack, so a saved thread is one word, and that is what the
scheduler is built on rather than an implementation detail of it.

``uint64_t sp;``
    the saved stack pointer.

``bool     stopped;``
    suspended by ctrl+z, and not to be picked until somebody says otherwise.

``struct cpu_usage cpu;``
    the timer ticks this thread was the one running when the timer went
    off, in ring 3 and in the kernel, and the times it left a cpu to wait
    or had it taken.

``unsigned console;``
    which screen this thread's output goes to, and which keyboard it may read.

``int  on_cpu;``
    which core this is on, or -1 for none.

``bool from_heap;``
    the boot thread is a static, everything else came from kmalloc.

``struct wait_entry *p_waits;``
    the entries it is on queues by, chained, ``own_entry`` the one
    ``waitq_enqueue`` uses, ``b_waiting``, whether it is in a wait, and
    ``b_woken``, whether anything has woken that wait.

``uint64_t u_wake_at;``
    when its wait ends if nothing it waits for comes first, 0 for never,
    and ``wake_timer``, the timer that ends it then.

``int pid;``
    which program this thread is running, or 0 for a kernel thread.

``void thread_set_name(struct thread *t, const char *name);``
    rename a thread in place.

``struct thread *thread_create(const char *name, void (*entry)(void *), void *arg);``
    build a thread that will start life inside entry(arg).

``struct thread *thread_create_parked(const char *name, void (*entry)(void *),``
    the same, but parked: it goes into the ring already blocked, so no other core can pick it up before its own has claimed it. a core building its idle thread needs exactly this, between creating one and saying "this is the kernel's", a ready thread is fair game to anybody

``void thread_free(struct thread *t);``
    give a dead thread's struct back.

``void thread_free_stack(struct thread *t);``
    hand a dead thread's stack back to the pmm, guard page and all


the timer interface
---------------------

something to be done at a time. the list is the kernel's one place for
deadlines: a wait's time limit, a sleep and a program's alarm are each a
timer on it, and the tick on the core that keeps the time runs it.

``struct ktimer { uint64_t u_due; ...``
    a time in ms since boot, and what is done then, ``expire(p_arg)``,
    once, from the tick and under the list's lock: it may wake and
    signal, and may not set or stop a timer.

``struct timer_setting timer_set(struct ktimer *p_timer, uint64_t u_due);``
    on, due at u_due, whether it was on or not, and what it was set to
    before, under one hold of the lock.

``struct timer_setting timer_stop(struct ktimer *p_timer);``
    off, and what it was set to. an expiry already going is finished by
    the time it returns.

``struct timer_setting timer_read(const struct ktimer *p_timer);``
    what it is set to.

``void timer_run(uint64_t u_now);``
    everything due by u_now gone off, soonest first.

``uint64_t timer_forward(uint64_t *p_due, uint64_t u_every, uint64_t u_now);``
    a time on a beat moved on to the first of its times after u_now, and
    how many beats that was: where something that repeats is due next.


the usermode interface
------------------------

entering ring 3, and everything that has to be true before a program runs:
the image loaded, the stack with its arguments, environment and auxiliary
vector, the descriptors the first program starts with, and the path back
in through a trap.

it is also where the ABI lives, since this is the code that decides what a
program is handed when it starts and what it finds when it asks for
something.

``#define USER_STACK_PAGES 256            /* a megabyte of room */``
    how big a stack ring 3 may grow to, and how much of it exists before the program starts.

``#define USER_STACK_TOP 0x0000700000000000ull``
    where user stacks go.

``#define USER_PROGRAM_BASE 0x0000555555554000ull``
    where a program built to be loaded anywhere is put: far above where
    one built for one place is linked, and far below where mmap puts
    things, its break growing up in between.

``#define EXEC_ARGS_MAX (128 * 1024)``
    how many bytes of arguments and environment, strings and pointers
    together, a program may be handed.

``int64_t exec_args_copy(uint64_t u_argv, uint64_t u_envp, struct exec_args *p_out);``
    the arguments and environment a program in ring 3 passed, copied into
    the kernel before the memory they are in goes away: 0, -EFAULT, -E2BIG
    or -ENOMEM. ``exec_args_free`` lets go.

``int user_spawn(const char *path, const struct exec_args *p_args, const char *cwd, int parent, int uid, bool announce, const char **error);``
    start a program, parked until ``user_start``, with the first console on
    0, 1 and 2, and return its pid, or 0 with ``*error`` set. the kernel
    starts ``/init`` this way, and nothing else.

``int64_t user_exec(str_path, str_name, p_args, p_out)``
    the calling process becomes the program at ``str_path``, keeping its
    pid, descriptors, working directory and uid, with its caught signals
    back to their defaults. ``str_name`` is what it was asked for by,
    which it is named for and a script's program is handed. 0 with
    ``p_out`` saying where the new program starts, or minus an errno with
    nothing changed at all

spawn and exec share everything up to the program being ready to run:
the scripts on the way followed, each to the program its first line
names, the file opened and its headers read, a fresh address space with
a region of the file for each segment, where it was linked or, for a
program built to be loaded anywhere, from ``USER_PROGRAM_BASE``, and the
same of its loader's from ``MMAP_BASE`` when it names one, which is
where it starts, none of it read yet, a stack and the arguments on it.
what differs is what goes around it. spawn makes a new process and a
thread for it. exec swaps the new address space in for the caller's and
destroys the old one, and only after everything that can fail has
already succeeded, so a failed exec leaves the caller running exactly
what it was. the ``execve`` call then rewrites the frame the syscall
exit path restores, so the return from the call is the new program's
first instruction.
