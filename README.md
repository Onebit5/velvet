# velvet

![ci](https://github.com/Onebit5/velvet/actions/workflows/ci.yml/badge.svg)

a 64-bit kernel for x86_64, written in C, started by a bootloader of its own or by a
hypervisor itself.

built to make what happens between "power button" and "shell prompt" legible, every
subsystem documented by why it is the way it is, and every promise to programs checked
against another kernel's answer.

it speaks linux's interface to programs, all the same: since 0.4.5 its system calls, its
signals and the layouts it hands back are the ones a static program built for linux on
x86_64 already expects, since 0.4.7 its terminals answer the way they expect too, and
since 0.4.8 a program's threads are the ones its thread library makes, since 0.4.9 its
`/proc` is laid out the way programs read it, since 0.4.10 a program linked against a
shared libc is started by the loader it names, and since 0.4.11 busybox, built for linux
and not touched, runs here, held to what its own tests say on linux. not linux's insides:
no modules, no driver api. what is left, the rest of what somebody else's programs take
for granted, is the rest of the 0.4.x series of [ROADMAP.md](ROADMAP.md), and the
non-goals are at the top of it.

it is a kernel and nothing more: what runs in ring 0, and the one thing this tree builds.
what starts it is a loader that speaks its boot protocol, such as
[philemon](https://github.com/Onebit5/philemon), a project of his own, or a hypervisor that
starts it itself, and the programs, a libc and a toolchain belong to whatever system is
built on a release of it.

what is in here: the boot protocol, which says what a loader leaves the kernel, and the
entry a hypervisor starts a kernel by; physical and virtual memory, with demand paging
and copy on write, and memory shared between processes, a file's carried back to it;
threads, processes, signals and an init; programs built to be loaded anywhere, the
loaders they name, and scripts; smp with a scheduler on every core; a root in memory made
of the archive the kernel is started with, and mounts on it, moved and pivoted; fat32,
and ext4 with extents and a journal, a file unlinked while it is open kept to its last
close on both, and through a crash; ahci, with the drives and their partitions as block
devices, e1000, ps/2, the console and the serial line; terminals on the consoles and
ptys, with sessions and job control, and fifos; and a tcp/ip stack, with an address a
program sets. there is no shell in it: what the kernel has to say about itself is in
`/proc` and the kernel log, for a program to read.

still a non-goal: being useful in any practical sense.

## the tree

laid out by subsystem, with no source at the root:

```
init/                  kmain, and the handoff the loader leaves behind
mm/ sched/ fs/ net/    the subsystems, each beside the headers only it reads
drivers/ lib/
include/velvet/        the headers more than one subsystem reads: <velvet/vfs.h>
include/uapi/velvet/   what programs compile against: the syscall numbers,
                       signals, keys and terminal flags
arch/x86_64/           the one architecture: its headers in include/asm/
                       (<asm/cpu.h>), and linker.ld
arch/none/             an architecture that does nothing, for portable-check
tests/ tools/          the host suites, the selftests, the checkers and the image builders
base/                  what the boot medium and the data disk are made of
```

the version is `VERSION`, `PATCHLEVEL` and `SUBLEVEL` at the top of the GNUmakefile,
and the build writes it into `<generated/version.h>` for the banner to print.

## building

you need `gcc`, `nasm`, `make`, `python3`, `musl-gcc` and `qemu` (any recentish versions).
musl is the libc the selftests are built with. on fedora:

```
dnf install gcc nasm make python3 musl-gcc musl-libc-static qemu-system-x86
```

then:

```
make lint            # the style guide, checked (whole tree, or FILES=fs/ext4.c)
make                 # the kernel, bin/velvet, and nothing else
make kselftest       # the host suites and checkers, then the selftests in ring 3 (TARGETS=sched for one)
make kernelrelease   # print the version
```

the selftests run on the kernel qemu starts itself, with an archive that carries no
programs but them, a checker, and an `/init` that mounts the disk, moves into it, asks
which selftests to run and runs them, as guest unless only root may, and powers off. a
machine with programs on it is a system built on this kernel.

another tree builds the kernel with `make -C path/to/velvet BINDIR=... OBJROOT=...
kernel tools`; [docs/building.rst](docs/building.rst) says what each of those is
for.

## releases

a release is a tag, `vX.Y.Z`, cut from `master` when a roadmap entry is done, and
never moved once it is pushed: a tree built on a release names it by its version alone,
so a tag that moved would hand it a different kernel under the same name.
[docs/versioning.rst](docs/versioning.rst) has the rest.

## documentation

the full documentation is in [`docs/`](docs/index.rst), split into pages
about the project and pages about the code:

- [**code style**](docs/coding-style.rst): how to write the code, name things, comment, and handle errors; where a header lives; the TODO/FIXME convention, and `make lint`
- [**contributing**](docs/contributing.rst): what belongs here, the workflow, commit messages, sign-off, review, patches by email, and the rule that **ci is the gate**
- [**building**](docs/building.rst): the toolchain, every make target, running it, and building it from another tree
- [**testing**](docs/testing.rst): the host suites, the checks against other implementations, and the selftests
- [**selftests**](docs/dev-tools/kselftest.rst): running them, writing one, and what a failing one means
- [**layout**](docs/layout.rst): the source tree, the headers, and the subsystem map
- [**releases**](docs/versioning.rst): how versions are cut, and what a release promises
- [**the system calls**](docs/syscalls.rst): the abi between ring 3 and the kernel

and one page per subsystem under [`docs/subsystems/`](docs/subsystems/index.rst):
[arch](docs/subsystems/arch.rst), [boot](docs/subsystems/boot.rst),
[mm](docs/subsystems/mm.rst), [sched](docs/subsystems/sched.rst),
[fs](docs/subsystems/fs.rst), [drivers](docs/subsystems/drivers.rst),
[net](docs/subsystems/net.rst), [lib](docs/subsystems/lib.rst),
[tools](docs/subsystems/tools.rst).

the kernel's history is its [releases](https://github.com/Onebit5/velvet/releases), each
with the pull requests it was made of. up to 0.4.10 it was a changelog in the tree, still
there at that tag, `git show v0.4.10:CHANGELOG.md`, which also says where the history
before 0.4.0 is kept.

## naming

things that need a name take one from the Persona series, when one fits:
the velvet room, igor, margaret, theodore, lavenza, and the arcana. it is a
flavour rather than a rule, and it is expected to fade after 1.0.0.

## license

GPL-2.0-only, see [LICENSE](LICENSE). Copyright (c) 2026 Jose A. Perez de Azpillaga.
that includes the console font, which is the vga 8x16 from linux's `lib/fonts/`,
GPL-2.0 like the rest.
