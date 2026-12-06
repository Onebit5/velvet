building
========

velvet builds with a normal toolchain into a kernel and nothing else,
and its selftests run on that kernel in qemu. there is no configure step,
and the one thing fetched is busybox's source, once, for the selftests'
disk.

requirements
------------

- ``gcc``, the machine's compiler, for the kernel, the host suites and the
  C tools, and a program linked against
  the machine's own libc, whose shared library and loader, found by
  ``ldd``, the disk carries as the machine has them. that libc has to be
  built for any x86_64, as the musl below does
- ``nasm``, for the ``.asm`` sources under ``arch/x86_64/``
- ``make``. GNU make, for the ``GNUmakefile``
- ``python3``, for the checks and image builders in ``tools/``. no
  third-party packages
- ``musl-gcc``, with musl's static libc, for the selftests and the
  ``/init`` their archive carries, and its shared one, which is musl's loader
  too, for the program the disk carries linked against it.
  ``MUSL_GCC=path`` names one built anywhere.
  the libc has to be built for any x86_64, as the programs are: the one
  in ubuntu's amd64v3 archive is built for a cpu with avx2, and a
  selftest linked with it stops at its first avx2 instruction
- the machine's linux headers, ``kernel-headers`` on fedora and
  ``linux-libc-dev`` on debian and ubuntu, which come with its compiler
  on both, for busybox: it is built against them and musl, since musl
  has a libc's headers and no kernel's
- ``bzip2``, which busybox's build packs its configuration with
- ``qemu-system-x86_64``, only for ``make kselftest``

on fedora:

.. code-block:: sh

   dnf install gcc nasm make python3 musl-gcc musl-libc-static bzip2 \
       qemu-system-x86

on debian or ubuntu:

.. code-block:: sh

   apt-get install gcc nasm make python3 musl-tools bzip2 qemu-system-x86

the targets
-----------

``make``
   the default target: the kernel, ``bin/velvet``, an elf64 executable,
   and nothing else. what starts it, and what it runs, is a system's to
   put around it: a loader that speaks `the boot protocol
   <subsystems/boot.rst>`_ hands it the machine, or a hypervisor that
   starts it itself, qemu's ``-kernel`` among them.

``make kernel``
   the same, by name, which is how a tree that builds this one asks.

``make tools``
   the C build tools, into ``bin/tests/``: ``mkext4``, ``mkfat``,
   ``gensyms``, ``bin2c``, ``checkfmt`` and ``fsckext4``.

``make kernelrelease``
   print the version: ``VERSION``, ``PATCHLEVEL`` and ``SUBLEVEL`` from the
   top of the ``GNUmakefile``, which is the one place it is written. see
   `releases <versioning.rst>`_.

``make lint``
   the style guide, as much of it as a machine can check: the header, the
   comment shape, the function brace, tabs, markers.
   the whole tree by default, or ``make lint FILES='fs/ext4.c'`` for the
   files you name. it is the first thing CI runs, because it needs nothing
   built.

``make kselftest``
   every check there is. first the host test suites and every checker,
   which need no qemu and take about half a minute, ``TARGETS=host`` on
   their own, and `testing`_ is the full account of them. then the
   selftests, in ring 3, on the kernel qemu starts with their archive as
   its initramfs and their disk as its one drive. `kernel selftests
   <dev-tools/kselftest.rst>`_ is the full account of those, running one
   by hand included. it is the command CI runs.

``make fuzz``
   the parsers that read from the wire and from disks, fed random and
   mutated input under ubsan. see `testing`_.

``make clean``
   remove ``bin/`` and ``obj/``.

the architecture knobs
----------------------

``ARCH`` selects the architecture and defaults to ``x86_64``, the only one
there is. the mechanism for more than one is kept deliberately. an
aarch64 port was written and removed, and the boundary it forced is most of
why ``arch/`` is worth anything. see `the architecture boundary
<subsystems/arch.rst>`_.

``make portable-check``
   compile the portable half of the kernel. ``mm/``, ``sched/``,
   ``fs/``, ``lib/``, most of ``drivers/``, against ``arch/none/``, an
   architecture whose every function is an empty stub. if it compiles,
   nothing above the line needs a machine. add ``LIST=1`` and the undefined
   symbols that come back are the porting checklist: every name a port
   would have to define.

``make arch-check ARCH=x86_64``
   compile ``arch/<ARCH>/`` and nothing else. this is what can honestly be
   said about an architecture with no boot code yet. ``CROSS=`` sets the
   toolchain prefix for a cross build.

building it from another tree
-----------------------------

a tree that ships this kernel builds a release of it with this makefile,
from the outside, wherever it cloned it to:

.. code-block:: sh

   make -C path/to/velvet BINDIR=$PWD/bin/kernel OBJROOT=$PWD/obj/kernel \
        kernel tools

``BINDIR`` and ``OBJROOT``
   where the outputs go. the defaults are ``bin`` and ``obj`` here; another
   tree points them into its own build directory, so a build there leaves
   nothing in this checkout.

``sources.mk``
   what the kernel is made of. a build that compiles the kernel with other
   tools, an assembler and a linker of its own for instance, includes this
   file rather than keeping a list of its own.

the include path and the version
   the same build needs the kernel's include path, ``include/`` and
   ``arch/x86_64/include/``, and a ``generated/version.h`` of its own on
   it, defining ``VELVET_VERSION`` from the three lines at the top of the
   ``GNUmakefile``. those lines are the first three of the file, in that
   order, so they can be read without being make.

``$(OBJROOT)/x86_64/kernel.objects``
   every object the kernel was linked from, in link order, written beside
   the kernel at each link, so another linker can be handed exactly the same
   inputs.

the suites and the python checkers find their images under ``bin/tests/``,
so ``make kselftest`` is run here with ``BINDIR`` left alone.

the build tree
--------------

everything generated comes back out with ``make clean``:

``bin/``
   the kernel; the archive the selftests run from, ``ramdisk.tar``, and
   the disk they run on, ``disk.img``, with busybox installed in
   ``busyboxroot/`` before it goes on; the test binaries and the C tools.

``obj/``
   one object tree per architecture. ``obj/x86_64/``, so switching
   ``ARCH`` and rebuilding does not link x86 objects into another
   machine's kernel and report a relocation error rather than what you did.
   and ``obj/include/generated/version.h``, which the build writes from the
   top of the ``GNUmakefile`` and rewrites only when the version changes.
   and ``obj/busybox/``: the release
   ``tools/testing/selftests/busybox/release.mk`` names, fetched once and
   checked by its sum, its source, unpacked afresh for each build, and
   the build's log. ``BUSYBOX_URL`` fetches it from a mirror, and a
   tarball with the right sum put there by hand is used as it is.

``base/diskroot/`` is input, not output: the files that go onto the
selftests' disk come from it, and the programs linked against musl's
shared libc and the machine's own go beside them, in ``bin/``, with
their loaders and libraries where each libc keeps them.
the archive qemu hands the kernel has no input directory of its own; it
is ``bin/init``, ``bin/selftests/`` and ``bin/bin/fsckext4``, packed.

notes
-----

- the kernel builds ``-Wall -Wextra`` and takes both seriously. a warning
  nobody can justify is a bug that has not happened yet.
- there is no boot image to make: the iso went in 0.1.12, and the disk
  philemon wrote for the kernel in 0.4.11. the kernel is what this tree
  makes, and an image to start it from is a system's.

.. _testing: testing.rst
