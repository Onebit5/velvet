docs
====

velvet is a 64-bit kernel for x86_64, written in C, booted by a bootloader
of its own. it is built to make what happens between "power button" and
"shell prompt" legible, every subsystem documented by why it is the way it
is, and every promise to programs checked against another kernel's answer.
this is its documentation: what each part is, why it is the way it is, and
how to work on it.

it is a kernel and nothing more. a libc, programs, and the tools that build
them belong to a system built on a release of this one, and are not here.

the documentation is split in two. the pages here at the root are *about the
project*: how to build it, how to test it, how to write and send a change.
the pages under `subsystems/ <subsystems/index.rst>`_ are *about the code*.
one page per subsystem, saying what it is for and what it decided.

the short version of the machine is in `README.md <../README.md>`_; where it
is going is `ROADMAP.md <../ROADMAP.md>`_, and where it has been is its
`releases <https://github.com/Onebit5/velvet/releases>`_.

start here
----------

if you are building it for the first time: `building <building.rst>`_.

if you are changing it: `code style <coding-style.rst>`_, then `testing
<testing.rst>`_ and `the selftests <dev-tools/kselftest.rst>`_, then
`contributing <contributing.rst>`_.

if you are reading it: `layout <layout.rst>`_ for the map, then the
subsystem page you care about.

about the project
-----------------

- `code style <coding-style.rst>`_: how to write the code, name things,
  comment, and handle errors; the TODO/FIXME convention.
- `contributing <contributing.rst>`_: the workflow, commit messages,
  sign-off, review, patches by email, and the rule that CI is the gate.
- `building <building.rst>`_: the toolchain, every make target, running
  it, and building it from inside another tree.
- `testing <testing.rst>`_: the host suites, the checks against other
  implementations, the selftests, and what CI runs.
- `layout <layout.rst>`_: the source tree and the subsystem map.
- `releases <versioning.rst>`_: how versions are cut, and why they are not
  in the log.

developer tools
---------------

- `kernel selftests <dev-tools/kselftest.rst>`_: programs that check, from
  ring 3, what the kernel promises ring 3. running them, writing one, and
  what a failing one means.

the subsystems
--------------

- `the architecture boundary <subsystems/arch.rst>`_: ``arch/``, and the
  one rule the build enforces.
- `the boot protocol <subsystems/boot.rst>`_: what a loader leaves the kernel,
  and where.
- `memory <subsystems/mm.rst>`_: frames, heap, page tables, demand paging,
  copy on write, pressure.
- `scheduling and processes <subsystems/sched.rst>`_: threads, the
  scheduler, locks, processes, signals, init.
- `filesystems <subsystems/fs.rst>`_: the namespace, the ramdisk, fat32,
  ext4, the journal, the block cache, partitions, pipes.
- `drivers <subsystems/drivers.rst>`_: console, serial, terminal, keyboard,
  mouse, timers, pci, sata, partitions.
- `networking <subsystems/net.rst>`_: ethernet through tcp, and sockets.
- `the library <subsystems/lib.rst>`_: printing, strings, checksums,
  dates, symbols.
- `the system calls <syscalls.rst>`_: the abi between ring 3 and the kernel,
  every call with the arguments it takes and what it gives back.
- `the tools <subsystems/tools.rst>`_: the checkers and image builders.

other files
-----------

- `README.md <../README.md>`_. what the kernel is, in one screen.
- `ROADMAP.md <../ROADMAP.md>`_. what it will be, version by version.
- `the releases <https://github.com/Onebit5/velvet/releases>`_. what it has
  been, version by version, and the pull requests each was made of.
- `LICENSE <../LICENSE>`_.
- `sources.mk <../sources.mk>`_. what the kernel is made of, for any build.
- `.github/workflows/ci.yml <../.github/workflows/ci.yml>`_. what CI runs.
