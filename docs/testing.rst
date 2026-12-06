testing
=======

most of this kernel can be tested without booting anything, and that is a
design decision rather than a happy accident. the parts that *think* are
kept separate from the parts that *touch hardware*, so the suites compile
the real kernel sources as ordinary linux programs and poke at them.

every behaviour change arrives with the suite that proves it. see `tests
come with the change <contributing.rst>`_ in the contributing guide.

how it works
------------

a function that would otherwise reach for the machine is written to take
what it needs as an argument:

- ``pmm_init_from_map()`` takes a memory map instead of asking the loader
  for one, so a test can fabricate one over a ``malloc``'d arena.
- ``keyboard_feed()`` takes a scancode instead of reading port 0x60.
- ``serial_feed()`` takes a byte.
- ``run_line()`` takes a string.

host builds define ``VELVET_HOSTED``, which turns ``irq_save()`` /
``irq_restore()`` into no-ops. userspace is not allowed to ``cli`` and has
nothing to lock out anyway. that is what lets the real spinlocks,
allocators and scheduler run in a test process. see `testability
<coding-style.rst>`_ for the rule that keeps this seam alive.

the host target
---------------

the first target of ``make kselftest``, and so the first thing CI runs.
no qemu, about half a minute, and on its own:

.. code-block:: sh

   make kselftest TARGETS=host

it builds and runs three kinds of thing.

the suites
~~~~~~~~~~

the suites in ``tests/test_*.c``, linked against the real kernel sources and
run as host programs. each prints ``ok`` or ``FAILED`` and a failure prints
the failing case. all of them:

``kprintf``, ``string``, ``ansi``, ``termios``, ``path``
   formatting, and two writers taking turns by the line; the copies, at
   every alignment; terminal escape sequences, the terminal discipline's
   decisions, and path resolution.

``mm``, ``buddy``, ``slab``, ``vmm``, ``addrspace``, ``pressure``
   the allocators and the page tables, including draining ram dry, every
   frame handed out exactly once, and a leak-free teardown.

``locks``, ``switch``, ``process``, ``signal``, ``futex``, ``init``
   eight real threads through the real allocators at once; a real context
   switch in userspace; pids, threads, zombies, file descriptors and a
   kill that races; signals; who a futex's wake reaches; and what init
   decides about a service that keeps dying. the system calls themselves
   are checked from where a program makes them, by the selftests below.

``gdt``, ``rtc``, ``acpi``, ``pci``, ``console``, ``keyboard``, ``serial``, ``mouse``, ``ksyms``, ``epoch``
   the x86 structures and the drivers, fed fabricated input. a machine's
   worth of firmware tables and every malformed one refused.

``ramdisk``, ``elf``, ``vfs``, ``fat32``, ``bcache``, ``ext4``, ``part``, ``mkfs``, ``pipe``, ``crash``, ``resize``
   the filesystems. a real image with long names and subdirectories, the
   block cache's eviction and write-back, inodes and bitmaps and the
   indirect block map, and mbr and gpt. the ``crash`` and ``resize`` suites
   stop the machine at every write one of those operations takes and demand
   a filesystem at each one.

``ramfs``
   files kept in memory: what a write puts where a read finds it, against
   a plain array of bytes, a frame for each page written and none for a
   hole, and every frame given back when the filesystem goes.

``net``, ``tcp``
   checksums, headers, sockets and connections, checked against packets
   captured from the rfcs rather than invented here.

``proc``, ``loadavg``, ``meminfo``, ``cpuinfo``
   /proc: a process's directory over a process table made up for it, the
   machine's files to the space, the load averages' arithmetic against
   what the averages must do, memory's three files over counts made up
   for them, and a core's block of cpuinfo, over a processor made up for
   it and over the build machine's own, held against what that machine's
   kernel says of it.

``tty``, ``boot``, ``pvh``, ``hash``, ``chacha20``, ``random``
   the terminal discipline, the boot protocol held field by field to the
   bytes revision 1 says a loader writes, the handoff read out of a start
   info like the one qemu gives a kernel it starts itself, crc32, and the
   generator behind /dev/random: its cipher held to the published test
   vector, and bytes that differ and look like they could be anything.

the foreign-implementation checks
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

a check written by the code it checks proves nothing. where another
implementation exists, the project tests against that instead:

``hashcheck``
   crc32 against ``zlib``, whole and in pieces.

``fsckcheck`` / ``fsck`` / ``mkfsck`` / ``growcheck``
   break a filesystem on purpose and demand this project's fsck finds it;
   then read the repaired image back with ``tools/readext4.py``, which
   shares no line with the checker.

``SELFTEST_BOTH``
   eleven of the selftests, the static programs below, ``fs/procself``,
   ``fs/procstat``, ``fs/ps``, ``mm/meminfo``, ``mm/shared``,
   ``sched/futex``, ``sched/pthread``, ``sched/robust``,
   ``sched/script``, ``sched/spawn`` and ``sched/usage``, run on the
   machine the build is on as well as on this kernel. they are written to
   say the same on any kernel with this one's interface: a process's own
   directory in /proc, every process as ps finds them there, what /proc
   says of the machine and its memory, memory mapped shared, futexes,
   within a process and between processes, a libc's threads and its
   robust mutexes, scripts, posix_spawn and what a process has had of the
   cpus, asked through a libc that has never heard of this kernel. the
   kernel the build runs on is the other implementation, and a test it
   passes and this one fails is this one wrong.

the static checks
~~~~~~~~~~~~~~~~~

``lint``
   the style guide, checked mechanically: the file header, the comment shape,
   the function brace, tabs and the ``//`` rule. ``make lint`` covers the
   tree and ``make lint FILES='fs/ext4.c'`` covers the files named. naming
   prefixes are warnings until the tree is converted. it runs before
   anything is built, on its own and in ci, so it is covered here rather
   than under the suites.

``checkfmt``
   every ``kprintf``/``panic`` format string against what ``lib/kprintf.c``
   actually implements. this exists because of a bug that cost an
   afternoon: gcc checks a format string against *real* printf, so it
   accepted a ``%-7s`` this formatter never implemented, which printed
   itself literally and read every later argument from the wrong slot.

``checkarch``
   no inline assembly and no x86 headers outside ``arch/``.

``portable-check``
   the portable half of the kernel compiled against ``arch/none/``.

``toolcheck``
   the C build tools against the python ones they replace.

``kselftest``
-------------

the one that needs a machine. the kernel's selftests: programs in
``tools/testing/selftests/`` that check from ring 3 what the kernel
promises ring 3, built against the uapi headers alone and run as guest
on the kernel qemu starts, with no loader. a machine that cannot boot
runs none of them, and one that panics anywhere fails the run, so the
boot is checked by every run of them. after the last, the run checks
that the machine powered itself off, and that the disk the tests used
was left unmounted and clean, read on the build machine by
``fsckext4`` and ``readext4.py``. the kernel is checked by what programs
on it can see, and the programs a system ships are that system's to
check.

.. code-block:: sh

   make kselftest                  # every test
   make kselftest TARGETS=sched    # the tests of one subsystem

`kernel selftests <dev-tools/kselftest.rst>`_ is the whole of it: running
them, writing one, the ``kselftest.h`` calls, and the rule a failing one is
read by, which is that the kernel does not break userspace.

running one suite
-----------------

each suite is an ordinary binary in ``bin/tests/``:

.. code-block:: sh

   make bin/tests/tcp
   ./bin/tests/tcp

``make kselftest`` is still the thing to run before pushing, because its
host target also runs the static checks and the foreign-implementation
comparisons, and a suite passing on its own does not mean the tree is
clean.

what CI does with all of this
-----------------------------

the workflow runs, in order: ``make``, then ``make kselftest``, which
runs the host suites first.
see `ci is the gate <contributing.rst>`_ for what happens when one of them
fails, which is: the pull request does not merge.

the smoke test
--------------

`contributing`_ covers the pre-push sequence. for a hand check of a
running machine, `running a test by hand
<dev-tools/kselftest.rst#running-a-test-by-hand>`_ gives you ``/init`` on
com1. the version-specific things worth poking after each change are in
the `releases <https://github.com/Onebit5/velvet/releases>`_: each is a
machine that booted, and the pull requests it lists say what to try.

.. _contributing: contributing.rst

the analysers, and what they are worth here
-------------------------------------------

``sparse`` runs over the kernel and is clean apart from four kinds of
warning, every one of which is deliberate:

- a memset of a whole cache or scroll buffer, which is what it is for
- casts that truncate a constant, in the big-endian helpers, where the
  truncation *is* the byte swap

the one real report is a cast of a compound literal to its own type in
``drivers/tty.c``, which is legal and pointless, and is tagged as such.

``smatch`` is installed and reports nothing at all, including on a file
written to dereference a null pointer on purpose, so it is not evidence of
anything and should not be listed as a check until somebody works out why.

``ubsan`` works in trap mode, which needs no runtime:

    make HOSTFLAGS="-std=gnu11 -Wall -Wextra -Wno-stringop-truncation \
        -Wno-stringop-overread -g -DVELVET_HOSTED -I. -Iinclude \
        -Iarch/x86_64/include -Iobj/include -DVELVET_ARCH_X86_64 \
        -fsanitize=undefined -fsanitize-trap=undefined \
        -fno-sanitize-recover=all" <the suites>

two traps for the unwary: make will not rebuild binaries that already exist,
so they have to be removed first or the flags never reach the compiler, and
the suite list has to be taken from ``TEST_BINS`` without the trailing colon
that the continuation puts on the last one. a ub built with trap mode
contains ``ud2`` instructions, and that is the way to tell it worked:

    objdump -d bin/tests/mm | grep -c ud2

the fuzzer
----------

``make fuzz`` builds ``tools/fuzz_parsers.c`` with ubsan in trap mode and
feeds random bytes, and random mutations of a valid seed, to the two parsers
that take input from the wire or from a disk:

- ``tcp_parse``, including lengths shorter than the header it is reading
- ``ustar_octal``, with fields of the wrong length and a size that never ends

two hundred thousand rounds of each takes about a second and a half. The seed is
fixed, so a run that finds something can be repeated exactly:

    bin/tests/fuzz_parsers 0x<seed>

As it stands both survive it: no crash, no hang and no trap.

It checks its seeds before it starts and refuses to run if one is refused,
which is not decoration: the first version of it wrote a tcp segment out by
hand with zeros in the checksum, so tcp_parse refused every input it was
ever given and the clean result was about nothing. A fuzzer that reports a
clean run over input the parser never reads is worse than no fuzzer, because
it is believed.

ubsan on the kernel itself
--------------------------

The suites are instrumented in the host build, which covers the code the
suites reach. The kernel can be instrumented too, and that is the only way
anything in ring 0, on the trap path, in a driver or on a second core is
checked at all. The flags go in through ``CFLAGS``, which has to be given in
full, because a value on the command line replaces the makefile's rather than
adding to it:

    make CFLAGS="<the flags the makefile uses> -fsanitize=undefined \
        -fsanitize-trap=undefined -fno-sanitize-recover=all"

Trap mode is what makes this possible in a freestanding kernel: every check
becomes a ``ud2`` instead of a call into a runtime that does not exist here.
So the way to tell the build worked is the same as for the suites:

    objdump -d bin/velvet | grep -c ud2

At 0.4.0 that was 13275 checks, and the boot test of the time, 95 checks
over the kernel and the programs it then shipped with, passed with them armed, on
one cpu and on two: the boot, the memory map, paging, both cores, the trap
path, the disk and keyboard drivers, the allocators, the filesystems,
syscalls, ring 3, signals and the shell.

What this does not cover, and it is worth knowing why: a read past the end of
a buffer that sits inside a larger allocation is not undefined behaviour as
the language sees it, so ubsan cannot see the dirent over-read that
``fs/ext4.c`` records as a fixme. That class needs asan, which has no usable
runtime on this machine, or a fuzzer aimed at the function, which is what
``make fuzz`` is for.
